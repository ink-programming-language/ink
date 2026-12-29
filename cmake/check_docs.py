#!/usr/bin/env python3
"""Verify grammar BNF files, token.def alignment, and Markdown doc links/anchors.

Requires Python 3.10 or newer.
"""

from __future__ import annotations

import argparse
from collections.abc import Iterator
from dataclasses import dataclass
from pathlib import Path
import re
import sys


MAIN_BNF_RELATIVE = Path("docs/Ink-grammar-Rules.bnf")
PREPROC_BNF_RELATIVE = Path("docs/Ink-Preprocessor-Rules.bnf")
LEXICAL_RULES_RELATIVE = Path("docs/Ink-Lexical-Rules.md")
TOKEN_DEF_RELATIVE = Path("src/include/ink/frontend/tokenizer/token.def")
DIAGNOSTIC_HEADER_RELATIVE = Path("src/include/ink/core/diagnostic/diagnostic.h")
SEMANTIC_README_RELATIVE = Path("docs/semantic/README.md")
ARCHITECTURE_DIR_RELATIVE = Path("docs/architecture")
RULE_DIRECTORIES = ("semantic", "std", "architecture")
ARCHITECTURE_DIAGNOSTIC_REGISTRIES = (
    ("S", 0x03, Path("docs/architecture/sema/diagnostics.md")),
    ("M", 0x06, Path("docs/architecture/inkmeta/format.md")),
    ("G", 0x07, Path("docs/architecture/codegen/driver.md")),
    ("D", 0x09, Path("docs/architecture/toolchain/diagnostics.md")),
    ("W", 0x0A, Path("docs/architecture/toolchain/diagnostics.md")),
    ("L", 0x0B, Path("docs/architecture/toolchain/diagnostics.md")),
)

MAIN_BNF_ROOT = "TranslationUnit"
PREPROC_BNF_ROOT = "PreprocessUnit"

MAIN_BNF_META_TOKENS = frozenset({"QUOTE_RAW_TOKEN"})
PREPROC_BNF_META_TOKENS = frozenset({"RAW_TOKEN"})


@dataclass(frozen=True)
class GrammarRule:
    name: str
    line: int
    rhs: str
    branch_count: int


@dataclass(frozen=True)
class TokenDefinitions:
    lexical_tokens: frozenset[str]
    keywords: frozenset[str]
    symbols: frozenset[str]
    directives: frozenset[str]
    symbol_map: dict[str, str]
    directive_map: dict[str, str]


def parse_diagnostic_domains(repository: Path) -> dict[str, tuple[int, str]]:
    """Derive DiagnosticDomain -> (domain_id, code_prefix) from diagnostic.h as SSOT."""
    header_path = repository / DIAGNOSTIC_HEADER_RELATIVE
    text = header_path.read_text(encoding="utf-8-sig")
    enum_match = re.search(r"enum\s+class\s+DiagnosticDomain\s*:\s*std::uint8_t\s*\{([^}]*)\};", text, re.S)
    if enum_match is None:
        raise ValueError(f"{header_path}: missing enum class DiagnosticDomain")
    domains: dict[str, tuple[int, str]] = {}
    for raw_line in enum_match.group(1).splitlines():
        line = raw_line.strip()
        if not line or line.startswith("//"):
            continue
        entry_match = re.match(r"^([A-Za-z_][A-Za-z0-9_]*)\s*=\s*(0x[0-9A-Fa-f]+)\s*,?(?:\s*//\s*INK-([A-Z]+))?", line)
        if entry_match is None:
            raise ValueError(f"{header_path}: unrecognized DiagnosticDomain entry: {line!r}")
        name = entry_match.group(1)
        domain_id = int(entry_match.group(2), 16)
        prefix = entry_match.group(3)
        if name == "Unknown":
            continue
        if domain_id == 0x04:
            raise ValueError(f"{header_path}: DiagnosticDomain '{name}' illegally assigns retired domain 0x04")
        if not prefix:
            raise ValueError(f"{header_path}: DiagnosticDomain '{name}' is missing trailing '// INK-<PREFIX>' annotation")
        domains[name] = (domain_id, prefix)
    return domains


def iter_markdown_lines(md_path: Path) -> Iterator[tuple[int, str, bool]]:
    """Yield (1-based line number, line text, in_code_fence) skipping fence delimiters themselves."""
    in_code_fence = False
    fence_char = ""
    fence_len = 0
    for lineno, line in enumerate(md_path.read_text(encoding="utf-8-sig").splitlines(), start=1):
        stripped = line.lstrip()
        fence_match = re.match(r"^(`{3,}|~{3,})", stripped)
        if fence_match:
            marker = fence_match.group(1)
            if not in_code_fence:
                in_code_fence = True
                fence_char = marker[0]
                fence_len = len(marker)
                continue
            if marker[0] == fence_char and len(marker) >= fence_len:
                in_code_fence = False
                fence_char = ""
                fence_len = 0
                continue
        yield lineno, line, in_code_fence


def _expand_token_def_includes(token_def_path: Path) -> str:
    text = token_def_path.read_text(encoding="utf-8-sig")
    include_root: Path | None = None
    for parent in token_def_path.resolve().parents:
        if (parent / "ink").is_dir():
            include_root = parent
            break
    if include_root is None:
        return text

    def replace_include(match: re.Match[str]) -> str:
        rel = match.group(1)
        included = include_root / rel
        if included.is_file():
            return included.read_text(encoding="utf-8-sig")
        return match.group(0)

    return re.sub(r'^\s*#\s*include\s*"(ink/[^"]+)"\s*$', replace_include, text, flags=re.M)


def parse_token_def(token_def_path: Path) -> TokenDefinitions:
    text = _expand_token_def_includes(token_def_path)
    lexical_tokens = re.findall(r'^INK_TOKEN\([^,]+,\s*"([^"]+)"\)', text, re.M)
    display_names = set(lexical_tokens)
    if len(display_names) != len(lexical_tokens):
        raise ValueError(f"{token_def_path}: duplicate lexical token display name")
    spellings: dict[str, str] = {}
    symbol_map: dict[str, str] = {}
    directive_map: dict[str, str] = {}
    for match in re.finditer(r'^INK_(KEYWORD|SYMBOL|DIRECTIVE)\([^,]+,\s*"([^"]+)",\s*"([^"]+)"\)', text, re.M):
        category, display_name, spelling = match.groups()
        if category == "KEYWORD" and display_name != "KW_" + spelling.upper():
            raise ValueError(f"{token_def_path}: keyword {spelling!r} has display name {display_name!r}, expected 'KW_{spelling.upper()}'")
        if display_name in display_names:
            raise ValueError(f"{token_def_path}: duplicate token display name {display_name!r}")
        display_names.add(display_name)
        if spelling in spellings:
            raise ValueError(f"{token_def_path}: duplicate token spelling {spelling!r}")
        spellings[spelling] = category
        if category == "SYMBOL":
            symbol_map[display_name] = spelling
        elif category == "DIRECTIVE":
            directive_map[display_name] = spelling
    keywords, symbols, directives = (frozenset(k for k, v in spellings.items() if v == name) for name in ("KEYWORD", "SYMBOL", "DIRECTIVE"))
    return TokenDefinitions(lexical_tokens=frozenset(lexical_tokens), keywords=keywords, symbols=symbols, directives=directives, symbol_map=symbol_map, directive_map=directive_map)


def check_lexical_rules(repository: Path, token_defs: TokenDefinitions) -> list[str]:
    lexical_path = repository / LEXICAL_RULES_RELATIVE
    if not lexical_path.is_file():
        return [f"{LEXICAL_RULES_RELATIVE.as_posix()}: missing lexical rules document"]
    ebnf_blocks: list[str] = []
    in_ebnf = False
    current_block: list[str] = []
    for line in lexical_path.read_text(encoding="utf-8-sig").splitlines():
        stripped = line.strip()
        if not in_ebnf:
            if stripped == "```ebnf":
                in_ebnf = True
                current_block = []
        else:
            if stripped == "```":
                ebnf_blocks.append("\n".join(current_block))
                in_ebnf = False
            else:
                current_block.append(line)
    ebnf_text = "\n".join(ebnf_blocks)
    rules: dict[str, str] = {}
    for match in re.finditer(r'^\s*([A-Za-z_][A-Za-z0-9_]*)\s*::=\s*((?:[^";]|"[^"]*")*?)\s*;', ebnf_text, re.M | re.S):
        rules[match.group(1)] = match.group(2)

    errors: list[str] = []
    rel = LEXICAL_RULES_RELATIVE.as_posix()

    if "keyword" not in rules:
        errors.append(f"{rel}: missing EBNF rule 'keyword'")
    else:
        doc_keywords = frozenset(re.findall(r'"([^"]+)"', rules["keyword"]))
        if doc_keywords != token_defs.keywords:
            missing = sorted(token_defs.keywords - doc_keywords)
            extra = sorted(doc_keywords - token_defs.keywords)
            errors.append(f"{rel}: 'keyword' EBNF does not match token.def (missing={missing}, extra={extra})")

    for group_name, expected_map in (("symbol", token_defs.symbol_map), ("directive", token_defs.directive_map)):
        if group_name not in rules:
            errors.append(f"{rel}: missing EBNF rule '{group_name}'")
            continue
        listed_names = [part.strip() for part in rules[group_name].split("|") if part.strip()]
        listed_set = frozenset(listed_names)
        expected_names = frozenset(expected_map.keys())
        if listed_set != expected_names:
            missing = sorted(expected_names - listed_set)
            extra = sorted(listed_set - expected_names)
            errors.append(f"{rel}: '{group_name}' EBNF members do not match token.def (missing={missing}, extra={extra})")
        for name, expected_spelling in sorted(expected_map.items()):
            rhs = rules.get(name)
            if rhs is None:
                errors.append(f"{rel}: missing EBNF spelling rule for '{name}'")
                continue
            quoted = re.findall(r'"([^"]+)"', rhs)
            if quoted != [expected_spelling]:
                errors.append(f"{rel}: EBNF rule '{name}' spells {quoted!r}, expected {[expected_spelling]!r}")

    if "token" not in rules:
        errors.append(f"{rel}: missing EBNF rule 'token'")
    else:
        doc_tokens = frozenset(part.strip() for part in rules["token"].split("|") if part.strip()) - {"keyword", "symbol", "directive"}
        if doc_tokens != token_defs.lexical_tokens:
            missing = sorted(token_defs.lexical_tokens - doc_tokens)
            extra = sorted(doc_tokens - token_defs.lexical_tokens)
            errors.append(f"{rel}: 'token' EBNF lexical set does not match token.def (missing={missing}, extra={extra})")

    return errors


def split_top_level_branches(rhs: str) -> list[str]:
    branches: list[str] = []
    current: list[str] = []
    depth = 0
    in_single_quote = False
    index = 0
    while index < len(rhs):
        ch = rhs[index]
        if in_single_quote:
            current.append(ch)
            if ch == "\\" and index + 1 < len(rhs):
                index += 1
                current.append(rhs[index])
            elif ch == "'":
                in_single_quote = False
        else:
            if ch == "'":
                in_single_quote = True
                current.append(ch)
            elif ch == "(":
                depth += 1
                current.append(ch)
            elif ch == ")":
                depth -= 1
                current.append(ch)
            elif ch == "|" and depth == 0:
                branches.append("".join(current).strip())
                current = []
            else:
                current.append(ch)
        index += 1
    branches.append("".join(current).strip())
    return branches


def parse_bnf_rules(bnf_path: Path) -> tuple[list[GrammarRule], list[str]]:
    lines = bnf_path.read_text(encoding="utf-8-sig").splitlines()
    rules: list[GrammarRule] = []
    errors: list[str] = []
    current_name: str | None = None
    current_line = 0
    current_rhs_parts: list[str] = []

    def flush() -> None:
        nonlocal current_name, current_line, current_rhs_parts
        if current_name is None:
            return
        rhs = " ".join(current_rhs_parts).strip()
        if not rhs:
            errors.append(f"{bnf_path.as_posix()}:{current_line}: empty RHS for rule '{current_name}'")
        branches = split_top_level_branches(rhs)
        rules.append(GrammarRule(name=current_name, line=current_line, rhs=rhs, branch_count=len(branches)))
        current_name = None
        current_line = 0
        current_rhs_parts = []

    for idx, raw_line in enumerate(lines):
        lineno = idx + 1
        stripped = raw_line.strip()
        if not stripped or stripped.startswith("//"):
            continue
        inline_match = re.match(r"^([A-Za-z_][A-Za-z0-9_]*)\s*::=(.*)$", stripped)
        if inline_match:
            flush()
            current_name = inline_match.group(1)
            current_line = lineno
            current_rhs_parts.append(inline_match.group(2).strip())
        elif re.match(r"^[A-Za-z_][A-Za-z0-9_]*$", stripped) and idx + 1 < len(lines) and lines[idx + 1].lstrip().startswith("::="):
            flush()
            current_name = stripped
            current_line = lineno
        elif stripped.startswith("::="):
            if current_name is None:
                errors.append(f"{bnf_path.as_posix()}:{lineno}: unexpected '::=' without rule name")
            else:
                current_rhs_parts.append(stripped[3:].strip())
        else:
            if current_name is None:
                errors.append(f"{bnf_path.as_posix()}:{lineno}: stray grammar content outside any rule: {stripped}")
            else:
                current_rhs_parts.append(stripped)
    flush()
    return rules, errors


def extract_rhs_symbols(rhs: str) -> tuple[set[str], set[str], set[str]]:
    quoted_terminals: set[str] = set()
    lexical_tokens: set[str] = set()
    non_terminals: set[str] = set()
    index = 0
    while index < len(rhs):
        ch = rhs[index]
        if ch == "'":
            end = index + 1
            chars: list[str] = []
            while end < len(rhs):
                if rhs[end] == "\\" and end + 1 < len(rhs):
                    chars.append(rhs[end + 1])
                    end += 2
                    continue
                if rhs[end] == "'":
                    break
                chars.append(rhs[end])
                end += 1
            quoted_terminals.add("".join(chars))
            index = end + 1
        elif ch.isalpha() or ch == "_":
            end = index + 1
            while end < len(rhs) and (rhs[end].isalnum() or rhs[end] == "_"):
                end += 1
            ident = rhs[index:end]
            if ident.isupper():
                lexical_tokens.add(ident)
            else:
                non_terminals.add(ident)
            index = end
        else:
            index += 1
    return quoted_terminals, lexical_tokens, non_terminals


def extract_first_non_terminal(branch: str) -> str | None:
    stripped = branch.lstrip()
    while stripped.startswith("("):
        stripped = stripped[1:].lstrip()
    match = re.match(r"^([A-Za-z_][A-Za-z0-9_]*)", stripped)
    if not match:
        return None
    ident = match.group(1)
    return None if ident.isupper() else ident


def check_grammar(bnf_path: Path, root_rule: str, meta_tokens: frozenset[str], allowed_quoted: frozenset[str], required_quoted: frozenset[str], allowed_lexical: frozenset[str], required_lexical: frozenset[str]) -> tuple[int, int, list[str]]:
    rules, errors = parse_bnf_rules(bnf_path)
    rule_map: dict[str, GrammarRule] = {}
    for rule in rules:
        if rule.name in rule_map:
            errors.append(f"{bnf_path.as_posix()}:{rule.line}: duplicate non-terminal '{rule.name}' (first defined at line {rule_map[rule.name].line})")
        else:
            rule_map[rule.name] = rule

    all_quoted: set[str] = set()
    all_lexical: set[str] = set()
    adjacency: dict[str, set[str]] = {}

    for rule in rules:
        quoted, lexical, non_terminals = extract_rhs_symbols(rule.rhs)
        all_quoted.update(quoted)
        all_lexical.update(lexical)
        adjacency[rule.name] = non_terminals
        for ref in sorted(non_terminals):
            if ref not in rule_map:
                errors.append(f"{bnf_path.as_posix()}:{rule.line}: rule '{rule.name}' references undefined non-terminal '{ref}'")
        for branch in split_top_level_branches(rule.rhs):
            if extract_first_non_terminal(branch) == rule.name:
                errors.append(f"{bnf_path.as_posix()}:{rule.line}: direct left recursion in rule '{rule.name}'")

    if root_rule not in rule_map:
        errors.append(f"{bnf_path.as_posix()}: missing root non-terminal '{root_rule}'")
    else:
        visited: set[str] = set()
        stack = [root_rule]
        while stack:
            node = stack.pop()
            if node in visited:
                continue
            visited.add(node)
            for nxt in adjacency.get(node, ()):
                if nxt in rule_map and nxt not in visited:
                    stack.append(nxt)
        orphans = sorted(set(rule_map) - visited)
        for orphan in orphans:
            errors.append(f"{bnf_path.as_posix()}:{rule_map[orphan].line}: unreachable non-terminal '{orphan}' from '{root_rule}'")

    unknown_quoted = sorted(all_quoted - allowed_quoted)
    for term in unknown_quoted:
        errors.append(f"{bnf_path.as_posix()}: quoted terminal {term!r} is not declared in token.def")
    missing_quoted = sorted(required_quoted - all_quoted)
    for term in missing_quoted:
        errors.append(f"{bnf_path.as_posix()}: token.def terminal {term!r} is unused in grammar")

    non_meta_lexical = all_lexical - meta_tokens
    unknown_lexical = sorted(non_meta_lexical - allowed_lexical)
    for tok in unknown_lexical:
        errors.append(f"{bnf_path.as_posix()}: lexical token '{tok}' is not declared in token.def")
    missing_lexical = sorted(required_lexical - non_meta_lexical)
    for tok in missing_lexical:
        errors.append(f"{bnf_path.as_posix()}: token.def lexical token '{tok}' is unused in grammar")

    total_branches = sum(rule.branch_count for rule in rules)
    return len(rules), total_branches, errors


def github_heading_slug(heading_text: str) -> str:
    cleaned = heading_text.strip()
    cleaned = re.sub(r"`([^`]*)`", r"\1", cleaned)
    cleaned = re.sub(r"\[([^\]]+)\]\([^)]+\)", r"\1", cleaned)
    cleaned = cleaned.lower()
    result_chars: list[str] = []
    for ch in cleaned:
        if ch.isalnum() or ch in {"-", "_", " "}:
            result_chars.append(ch)
    return "".join(result_chars).strip().replace(" ", "-")


def collect_rule_headings(md_path: Path) -> set[str]:
    """Extract lowercase hyphenated rule headings (H2..H6) outside fenced code blocks."""
    rules: set[str] = set()
    for _, line, in_code_fence in iter_markdown_lines(md_path):
        if not in_code_fence and (match := re.fullmatch(r"#{2,6}\s+([a-z][a-z0-9-]+)\s*", line)):
            rules.add(match[1])
    return rules


def collect_markdown_anchors(md_path: Path) -> tuple[set[str], list[tuple[int, str]]]:
    anchors: set[str] = set()
    rule_ids: list[tuple[int, str]] = []
    seen_slugs: dict[str, int] = {}
    for lineno, line, in_code_fence in iter_markdown_lines(md_path):
        if in_code_fence:
            continue
        heading_match = re.match(r"^(#{1,6})\s+(.+?)\s*#*\s*$", line)
        if not heading_match:
            continue
        level = len(heading_match.group(1))
        text = heading_match.group(2).strip()
        base_slug = github_heading_slug(text)
        count = seen_slugs.get(base_slug, 0)
        seen_slugs[base_slug] = count + 1
        anchor = base_slug if count == 0 else f"{base_slug}-{count}"
        anchors.add(anchor)
        if level in {3, 4} and re.fullmatch(r"[a-z][a-z0-9-]*", text):
            rule_ids.append((lineno, text))
    return anchors, rule_ids


def parse_deprecated_rule_ids(semantic_readme_path: Path) -> set[str]:
    text = semantic_readme_path.read_text(encoding="utf-8-sig")
    marker = "## 已废弃规则编号"
    start = text.find(marker)
    if start == -1:
        return set()
    section = text[start:]
    deprecated: set[str] = set()
    for line in section.splitlines():
        match = re.match(r"^\|\s*`([a-z][a-z0-9-]*)`\s*\|", line.strip())
        if match:
            deprecated.add(match.group(1))
    return deprecated


def extract_markdown_links(line: str) -> list[str]:
    targets: list[str] = []
    index = 0
    length = len(line)
    while index < length:
        if line[index] == "`":
            tick_end = index
            while tick_end < length and line[tick_end] == "`":
                tick_end += 1
            ticks = line[index:tick_end]
            closing = line.find(ticks, tick_end)
            if closing == -1:
                break
            index = closing + len(ticks)
            continue
        if line[index] == "[" and (index == 0 or line[index - 1] != "!"):
            close_bracket = index + 1
            in_ticks = False
            while close_bracket < length:
                if line[close_bracket] == "`":
                    in_ticks = not in_ticks
                elif line[close_bracket] == "]" and not in_ticks:
                    break
                close_bracket += 1
            if close_bracket + 1 < length and line[close_bracket + 1] == "(":
                close_paren = line.find(")", close_bracket + 2)
                if close_paren != -1:
                    target = line[close_bracket + 2:close_paren].strip()
                    if target and " " not in target:
                        targets.append(target)
                    index = close_paren + 1
                    continue
        index += 1
    return targets


def check_markdown_and_bnf_links(repository: Path) -> tuple[int, int, list[str]]:
    docs_dir = repository / "docs"
    md_files = sorted(docs_dir.rglob("*.md"))
    bnf_files = sorted(docs_dir.rglob("*.bnf"))
    errors: list[str] = []

    anchors_by_file: dict[Path, set[str]] = {}
    rule_owners: dict[str, tuple[Path, int]] = {}
    deprecated_rule_ids = parse_deprecated_rule_ids(repository / SEMANTIC_README_RELATIVE)

    for md_path in md_files:
        resolved = md_path.resolve()
        anchors, rule_ids = collect_markdown_anchors(resolved)
        anchors_by_file[resolved] = anchors
        if md_path.relative_to(docs_dir).parts[0] in RULE_DIRECTORIES:
            for lineno, rule_id in rule_ids:
                if rule_id in deprecated_rule_ids:
                    errors.append(f"{md_path.relative_to(repository).as_posix()}:{lineno}: rule ID '{rule_id}' reuses a deprecated ID")
                if rule_id in rule_owners:
                    prev_path, prev_line = rule_owners[rule_id]
                    errors.append(f"{md_path.relative_to(repository).as_posix()}:{lineno}: duplicate rule ID '{rule_id}' (already defined at {prev_path.relative_to(repository).as_posix()}:{prev_line})")
                else:
                    rule_owners[rule_id] = (resolved, lineno)

    checked_links = 0
    for md_path in md_files:
        for lineno, line, in_code_fence in iter_markdown_lines(md_path):
            if in_code_fence:
                continue
            for target in extract_markdown_links(line):
                if target.startswith(("http://", "https://", "mailto:")):
                    continue
                checked_links += 1
                if "#" in target:
                    file_part, anchor_part = target.split("#", 1)
                else:
                    file_part, anchor_part = target, ""
                target_path = md_path.resolve() if not file_part else (md_path.parent / file_part).resolve()
                if not target_path.exists():
                    errors.append(f"{md_path.relative_to(repository).as_posix()}:{lineno}: broken link target '{target}'")
                    continue
                if anchor_part:
                    target_anchors = anchors_by_file.get(target_path)
                    if target_anchors is None:
                        errors.append(f"{md_path.relative_to(repository).as_posix()}:{lineno}: anchor '#{anchor_part}' points to non-Markdown file '{target}'")
                    elif anchor_part not in target_anchors:
                        errors.append(f"{md_path.relative_to(repository).as_posix()}:{lineno}: broken anchor '{target}' (missing '#{anchor_part}')")

    bnf_ref_pattern = re.compile(r"(docs/[A-Za-z0-9_./-]+\.md)#([a-z][a-z0-9-]*)((?:、#[a-z][a-z0-9-]*)*)")
    for bnf_path in bnf_files:
        for lineno, line in enumerate(bnf_path.read_text(encoding="utf-8-sig").splitlines(), start=1):
            for match in bnf_ref_pattern.finditer(line):
                rel_file = match.group(1)
                first_anchor = match.group(2)
                extra_anchors = re.findall(r"#([a-z][a-z0-9-]*)", match.group(3))
                target_path = (repository / rel_file).resolve()
                if not target_path.exists():
                    errors.append(f"{bnf_path.relative_to(repository).as_posix()}:{lineno}: broken reference file '{rel_file}'")
                    continue
                target_anchors = anchors_by_file.get(target_path, set())
                for anchor in [first_anchor, *extra_anchors]:
                    checked_links += 1
                    if anchor not in target_anchors:
                        errors.append(f"{bnf_path.relative_to(repository).as_posix()}:{lineno}: broken reference '{rel_file}#{anchor}'")

    return len(rule_owners), checked_links, errors


def parse_architecture_diagnostic_registry(registry_path: Path, prefix: str, domain_id: int, repository: Path) -> tuple[set[int], list[str]]:
    defined_codes: set[int] = set()
    errors: list[str] = []
    if not registry_path.exists():
        errors.append(f"{registry_path.relative_to(repository).as_posix()}: missing diagnostic registry file")
        return defined_codes, errors

    row_pattern = re.compile(rf"^\|\s*`INK-{re.escape(prefix)}(\d{{4}})`\s*\|\s*`(0x[0-9A-Fa-f]{{8}}U)`\s*\|")
    for lineno, line, in_code_fence in iter_markdown_lines(registry_path):
        if in_code_fence:
            continue
        match = row_pattern.match(line.strip())
        if not match:
            continue
        code_num = int(match.group(1))
        hex_text = match.group(2)
        expected_num = (domain_id << 24) | code_num
        actual_num = int(hex_text[:-1], 16)
        code_label = f"INK-{prefix}{code_num:04d}"
        if code_num in defined_codes:
            errors.append(f"{registry_path.relative_to(repository).as_posix()}:{lineno}: duplicate diagnostic code '{code_label}'")
        else:
            defined_codes.add(code_num)
        if actual_num != expected_num:
            errors.append(f"{registry_path.relative_to(repository).as_posix()}:{lineno}: diagnostic '{code_label}' hex '{hex_text}' does not match expected '0x{expected_num:08X}U'")
    return defined_codes, errors


def check_architecture_diagnostics(repository: Path) -> tuple[int, int, list[str]]:
    errors: list[str] = []
    defined_by_prefix: dict[str, set[int]] = {}
    registry_paths: set[Path] = set()
    for prefix, domain_id, rel_path in ARCHITECTURE_DIAGNOSTIC_REGISTRIES:
        registry_path = (repository / rel_path).resolve()
        registry_paths.add(registry_path)
        codes, reg_errors = parse_architecture_diagnostic_registry(registry_path, prefix, domain_id, repository)
        defined_by_prefix[prefix] = codes
        errors.extend(reg_errors)

    arch_dir = repository / ARCHITECTURE_DIR_RELATIVE
    md_files = sorted(arch_dir.rglob("*.md"))
    prefix_alternation = "|".join(re.escape(p) for p in sorted(defined_by_prefix, key=lambda item: (-len(item), item)))
    single_pattern = re.compile(rf"\bINK-({prefix_alternation})(\d{{4}})\b")
    range_pattern = re.compile(rf"(?:\[?`INK-({prefix_alternation})(\d{{4}})`(?:\]\([^)]*\))?)\s*[–—-]\s*(?:\[?`INK-({prefix_alternation})(\d{{4}})`(?:\]\([^)]*\))?)")
    hex_band_pattern = re.compile(r"^\s*[：:]\s*`0x[0-9A-Fa-f]{8}U`\s*[–—-]\s*`0x[0-9A-Fa-f]{8}U`")

    checked_refs = 0
    for md_path in md_files:
        resolved = md_path.resolve()
        is_registry = resolved in registry_paths
        for lineno, line, in_code_fence in iter_markdown_lines(md_path):
            if not in_code_fence and re.match(r"^#{1,6}\s+", line):
                continue

            for match in single_pattern.finditer(line):
                checked_refs += 1
                prefix = match.group(1)
                code_num = int(match.group(2))
                if code_num not in defined_by_prefix[prefix]:
                    errors.append(f"{md_path.relative_to(repository).as_posix()}:{lineno}: reference to undefined diagnostic 'INK-{prefix}{code_num:04d}'")

            if in_code_fence:
                continue
            for match in range_pattern.finditer(line):
                start_prefix = match.group(1)
                start_num = int(match.group(2))
                end_prefix = match.group(3)
                end_num = int(match.group(4))
                if start_prefix != end_prefix:
                    errors.append(f"{md_path.relative_to(repository).as_posix()}:{lineno}: diagnostic range crosses domains ('INK-{start_prefix}{start_num:04d}' to 'INK-{end_prefix}{end_num:04d}')")
                    continue
                if start_num > end_num:
                    errors.append(f"{md_path.relative_to(repository).as_posix()}:{lineno}: inverted diagnostic range 'INK-{start_prefix}{start_num:04d}'–'INK-{end_prefix}{end_num:04d}'")
                    continue
                if is_registry and hex_band_pattern.match(line[match.end():]):
                    continue
                missing = [num for num in range(start_num, end_num + 1) if num not in defined_by_prefix[start_prefix]]
                if missing:
                    missing_labels = ", ".join(f"INK-{start_prefix}{num:04d}" for num in missing[:5])
                    if len(missing) > 5:
                        missing_labels += f", ... ({len(missing)} total)"
                    errors.append(f"{md_path.relative_to(repository).as_posix()}:{lineno}: diagnostic range 'INK-{start_prefix}{start_num:04d}'–'INK-{end_prefix}{end_num:04d}' spans undefined gap code(s): {missing_labels}")

    total_defined = sum(len(codes) for codes in defined_by_prefix.values())
    return total_defined, checked_refs, errors


def parse_arguments() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--repo", type=Path, default=Path(__file__).resolve().parent.parent, help="Repository root directory.")
    return parser.parse_args()


def main() -> int:
    arguments = parse_arguments()
    repository = arguments.repo.resolve()
    try:
        token_defs = parse_token_def(repository / TOKEN_DEF_RELATIVE)
        diagnostic_domains = parse_diagnostic_domains(repository)
    except ValueError as error:
        print(f"ERROR: {error}", file=sys.stderr)
        return 1

    registry_domain_errors: list[str] = []
    prefix_to_domain_id = {code_prefix: domain_id for domain_id, code_prefix in diagnostic_domains.values()}
    for prefix, expected_id, rel_path in ARCHITECTURE_DIAGNOSTIC_REGISTRIES:
        actual_id = prefix_to_domain_id.get(prefix)
        if actual_id != expected_id:
            registry_domain_errors.append(f"{DIAGNOSTIC_HEADER_RELATIVE.as_posix()}: ARCHITECTURE_DIAGNOSTIC_REGISTRIES maps INK-{prefix} ({rel_path.as_posix()}) to domain 0x{expected_id:02X}, but diagnostic.h defines {f'0x{actual_id:02X}' if actual_id is not None else 'no matching prefix'}")

    main_allowed_quoted = token_defs.keywords | token_defs.symbols
    main_nts, main_branches, main_errors = check_grammar(repository / MAIN_BNF_RELATIVE, MAIN_BNF_ROOT, MAIN_BNF_META_TOKENS, main_allowed_quoted, main_allowed_quoted, token_defs.lexical_tokens, token_defs.lexical_tokens)

    preproc_allowed_quoted = token_defs.directives | token_defs.keywords | token_defs.symbols
    preproc_nts, preproc_branches, preproc_errors = check_grammar(repository / PREPROC_BNF_RELATIVE, PREPROC_BNF_ROOT, PREPROC_BNF_META_TOKENS, preproc_allowed_quoted, token_defs.directives, token_defs.lexical_tokens, frozenset({"END_OF_FILE"}))

    lexical_errors = check_lexical_rules(repository, token_defs)
    rule_id_count, link_count, link_errors = check_markdown_and_bnf_links(repository)
    diag_def_count, diag_ref_count, diag_errors = check_architecture_diagnostics(repository)

    all_errors = [*registry_domain_errors, *main_errors, *preproc_errors, *lexical_errors, *link_errors, *diag_errors]
    if all_errors:
        for error in all_errors:
            print(f"ERROR: {error}", file=sys.stderr)
        print(f"Documentation check failed with {len(all_errors)} error(s).", file=sys.stderr)
        return 1

    print(f"OK: {MAIN_BNF_RELATIVE.as_posix()} ({main_nts} non-terminals, {main_branches} branches)")
    print(f"OK: {PREPROC_BNF_RELATIVE.as_posix()} ({preproc_nts} non-terminals, {preproc_branches} branches)")
    print(f"OK: token.def alignment ({len(token_defs.lexical_tokens)} lexical, {len(token_defs.keywords)} keywords, {len(token_defs.symbols)} symbols, {len(token_defs.directives)} directives)")
    print(f"OK: documentation ({rule_id_count} rule IDs, {link_count} validated links/anchors)")
    print(f"OK: architecture diagnostics ({diag_def_count} registered codes, {diag_ref_count} validated references)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
