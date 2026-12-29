#!/usr/bin/env python3
"""Generate editors/textmate/syntaxes/ink.tmLanguage.json from lexical/tokenizer .def SSOTs."""

from __future__ import annotations

import json
import pathlib
import re
import sys


REPO_ROOT = pathlib.Path(__file__).resolve().parent.parent
KEYWORDS_DEF = REPO_ROOT / "src" / "include" / "ink" / "lexical" / "keywords.def"
TOKEN_DEF = REPO_ROOT / "src" / "include" / "ink" / "frontend" / "tokenizer" / "token.def"
OUT_GRAMMAR = REPO_ROOT / "editors" / "textmate" / "syntaxes" / "ink.tmLanguage.json"

CONTROL_KEYWORDS = {
    "async",
    "await",
    "break",
    "case",
    "continue",
    "default",
    "defer",
    "do",
    "elif",
    "else",
    "for",
    "if",
    "in",
    "orelse",
    "return",
    "switch",
    "where",
    "while",
    "yield",
}
DECLARATION_KEYWORDS = {
    "attribute",
    "class",
    "decorator",
    "enum",
    "extend",
    "from",
    "func",
    "func_ptr",
    "generator",
    "import",
    "interface",
    "lambda",
    "struct",
    "template",
    "union",
    "using",
    "var",
}
MODIFIER_KEYWORDS = {
    "comptime",
    "const",
    "forward",
    "private",
    "public",
    "static",
}
CONSTANT_KEYWORDS = {"false", "nullptr", "true"}
LANGUAGE_VAR_KEYWORDS = {"self", "super"}
OPERATOR_KEYWORDS = {"as", "delete", "is", "new", "quote"}


def parse_keywords(path: pathlib.Path) -> list[str]:
    text = path.read_text(encoding="utf-8")
    return re.findall(r'INK_KEYWORD\([^,]+,\s*"[^"]+",\s*"([^"]+)"\)', text)


def parse_directives(path: pathlib.Path) -> list[str]:
    text = path.read_text(encoding="utf-8")
    return re.findall(r'INK_DIRECTIVE\([^,]+,\s*"[^"]+",\s*"([^"]+)"\)', text)


def parse_symbols(path: pathlib.Path) -> list[str]:
    text = path.read_text(encoding="utf-8")
    return re.findall(r'INK_SYMBOL\([^,]+,\s*"[^"]+",\s*"([^"]+)"\)', text)


def word_pattern(words: list[str]) -> str:
    return r"\b(" + "|".join(re.escape(w) for w in sorted(words)) + r")\b"


def build_grammar() -> dict:
    keywords = parse_keywords(KEYWORDS_DEF)
    directives = parse_directives(TOKEN_DEF)
    symbols = parse_symbols(TOKEN_DEF)

    categorized = (
        CONTROL_KEYWORDS
        | DECLARATION_KEYWORDS
        | MODIFIER_KEYWORDS
        | CONSTANT_KEYWORDS
        | LANGUAGE_VAR_KEYWORDS
        | OPERATOR_KEYWORDS
    )
    missing = set(keywords) - categorized
    extra = categorized - set(keywords)
    if missing or extra:
        raise ValueError(f"Keyword category drift: missing={sorted(missing)}, extra={sorted(extra)}")

    operator_symbols = [
        s for s in symbols if s not in {"(", ")", "[", "]", "{", "}", ",", ";", ":", "."}
    ]
    operator_symbols.sort(key=lambda s: (-len(s), s))
    operator_regex = "|".join(re.escape(s) for s in operator_symbols)
    directive_regex = "(?:" + "|".join(re.escape(d) for d in sorted(directives, key=lambda s: (-len(s), s))) + r")\b"

    return {
        "$schema": "https://raw.githubusercontent.com/martinring/tmlanguage/master/tmlanguage.json",
        "name": "Ink",
        "scopeName": "source.ink",
        "fileTypes": ["ink"],
        "patterns": [
            {"include": "#comments"},
            {"include": "#directives"},
            {"include": "#strings"},
            {"include": "#chars"},
            {"include": "#numbers"},
            {"include": "#keywords"},
            {"include": "#operators"},
        ],
        "repository": {
            "comments": {
                "patterns": [
                    {"name": "comment.line.documentation.ink", "match": r"///(?!/).*$"},
                    {"name": "comment.line.double-slash.ink", "match": r"//.*$"},
                    {"name": "comment.block.documentation.ink", "begin": r"/\*\*(?!\*)", "end": r"\*/"},
                    {"name": "comment.block.ink", "begin": r"/\*", "end": r"\*/"},
                ]
            },
            "directives": {
                "patterns": [
                    {"name": "meta.preprocessor.ink", "match": directive_regex},
                ]
            },
            "strings": {
                "patterns": [
                    {"name": "string.quoted.triple.raw.ink", "begin": r'[rR]"""', "end": r'"""'},
                    {
                        "name": "string.quoted.triple.ink",
                        "begin": r'"""',
                        "end": r'"""',
                        "patterns": [{"name": "constant.character.escape.ink", "match": r"\\."}],
                    },
                    {"name": "string.quoted.double.raw.ink", "begin": r'[rR]"', "end": r'"'},
                    {
                        "name": "string.quoted.double.ink",
                        "begin": r'"',
                        "end": r'"',
                        "patterns": [{"name": "constant.character.escape.ink", "match": r"\\."}],
                    },
                ]
            },
            "chars": {
                "patterns": [
                    {
                        "name": "string.quoted.single.ink",
                        "begin": r"'",
                        "end": r"'",
                        "patterns": [{"name": "constant.character.escape.ink", "match": r"\\."}],
                    }
                ]
            },
            "numbers": {
                "patterns": [
                    {"name": "constant.numeric.hex.ink", "match": r"\b0[xX][0-9A-Fa-f_]+\b"},
                    {"name": "constant.numeric.binary.ink", "match": r"\b0[bB][01_]+\b"},
                    {"name": "constant.numeric.octal.ink", "match": r"\b0[oO][0-7_]+\b"},
                    {
                        "name": "constant.numeric.float.ink",
                        "match": r"\b[0-9][0-9_]*\.[0-9][0-9_]*(?:[eE][+-]?[0-9_]+)?(?:f32|f64)?\b",
                    },
                    {
                        "name": "constant.numeric.integer.ink",
                        "match": r"\b[0-9][0-9_]*(?:(?:i|u)(?:8|16|32|64|size)|f32|f64)?\b",
                    },
                ]
            },
            "keywords": {
                "patterns": [
                    {"name": "keyword.control.ink", "match": word_pattern(list(CONTROL_KEYWORDS))},
                    {"name": "keyword.declaration.ink", "match": word_pattern(list(DECLARATION_KEYWORDS))},
                    {"name": "storage.modifier.ink", "match": word_pattern(list(MODIFIER_KEYWORDS))},
                    {"name": "constant.language.ink", "match": word_pattern(list(CONSTANT_KEYWORDS))},
                    {"name": "variable.language.ink", "match": word_pattern(list(LANGUAGE_VAR_KEYWORDS))},
                    {"name": "keyword.operator.word.ink", "match": word_pattern(list(OPERATOR_KEYWORDS))},
                ]
            },
            "operators": {
                "patterns": [
                    {"name": "keyword.operator.ink", "match": operator_regex},
                ]
            },
        },
    }


def main() -> int:
    check_mode = "--check" in sys.argv[1:]
    rendered = json.dumps(build_grammar(), indent=2, ensure_ascii=False) + "\n"
    if check_mode:
        if not OUT_GRAMMAR.exists() or OUT_GRAMMAR.read_text(encoding="utf-8") != rendered:
            sys.stderr.write(f"Out-of-date TextMate grammar: {OUT_GRAMMAR}\n")
            return 1
        return 0
    OUT_GRAMMAR.parent.mkdir(parents=True, exist_ok=True)
    OUT_GRAMMAR.write_text(rendered, encoding="utf-8", newline="\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
