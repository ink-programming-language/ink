const assert = require("node:assert/strict");
const fs = require("node:fs/promises");
const path = require("node:path");
const oniguruma = require("vscode-oniguruma");
const { Registry, parseRawGrammar } = require("vscode-textmate");

async function verify() {
    const wasm = await fs.readFile(require.resolve("vscode-oniguruma/release/onig.wasm"));
    await oniguruma.loadWASM(wasm);
    const grammarPath = path.join(__dirname, "syntaxes", "ink.tmLanguage.json");
    const rawGrammar = await fs.readFile(grammarPath, "utf8");
    const registry = new Registry({
        onigLib: Promise.resolve(oniguruma),
        loadGrammar: async (scopeName) => {
            if (scopeName === "source.ink") {
                return parseRawGrammar(rawGrammar, grammarPath);
            }
            return null;
        }
    });
    const grammar = await registry.loadGrammar("source.ink");
    assert.ok(grammar, "failed to load source.ink grammar");

    const checkToken = (line, needle, expectedScope) => {
        const result = grammar.tokenizeLine(line, null);
        const token = result.tokens.find((t) => line.slice(t.startIndex, t.endIndex) === needle);
        assert.ok(token, `token '${needle}' not found in line: ${line}`);
        assert.ok(
            token.scopes.includes(expectedScope),
            `expected scope '${expectedScope}' for '${needle}', got ${JSON.stringify(token.scopes)}`
        );
    };

    checkToken("public func main() -> i32 { return 42; }", "public", "storage.modifier.ink");
    checkToken("public func main() -> i32 { return 42; }", "func", "keyword.declaration.ink");
    checkToken("public func main() -> i32 { return 42; }", "return", "keyword.control.ink");
    checkToken("public func main() -> i32 { return 42; }", "42", "constant.numeric.integer.ink");
    checkToken("#if target.os == \"windows\"", "#if", "meta.preprocessor.ink");
    checkToken("/// doc comment", "/// doc comment", "comment.line.documentation.ink");
    checkToken("//// banner comment", "//// banner comment", "comment.line.double-slash.ink");
    checkToken("/** block comment */", "/*", "comment.block.ink");
    {
        const res = grammar.tokenizeLine("/** block comment */", null);
        const docTok = res.tokens.find((t) => t.scopes.includes("comment.block.documentation.ink"));
        assert.equal(docTok, undefined, "/** block comment */ must not be highlighted as block doc comment");
    }
    checkToken("const f: func_ptr(i32) -> bool = nullptr;", "func_ptr", "keyword.declaration.ink");
    checkToken("const f: func_ptr(i32) -> bool = nullptr;", "nullptr", "constant.language.ink");

    // Lexical edge cases aligned with docs/Ink-Lexical-Rules.md:
    // 1. Standalone '_' is an operator/wildcard, while '_' inside identifiers is NOT an operator.
    checkToken("for (_ in items) {}", "_", "keyword.operator.ink");
    {
        const res = grammar.tokenizeLine("var my_var = 1;", null);
        const underscoreOp = res.tokens.find((t) => t.scopes.includes("keyword.operator.ink") && "var my_var = 1;".slice(t.startIndex, t.endIndex) === "_");
        assert.equal(underscoreOp, undefined, "underscore inside identifier must not be highlighted as operator");
    }
    // 2. '!is' / '!in' require non-XID_Continue right boundary ('!isEmpty' must split '!' + 'isEmpty').
    checkToken("if (x !is i32 && y !in xs) {}", "!is", "keyword.operator.ink");
    checkToken("if (x !is i32 && y !in xs) {}", "!in", "keyword.operator.ink");
    {
        const line = "if (!isEmpty && !index) {}";
        const res = grammar.tokenizeLine(line, null);
        const badOp = res.tokens.find((t) => {
            const text = line.slice(t.startIndex, t.endIndex);
            return text === "!is" || text === "!in";
        });
        assert.equal(badOp, undefined, "'!isEmpty' / '!index' must not be tokenized as '!is'/'!in'");
    }
    // 3. Exponent-only decimal floats match; invalid '_' separators and numeric suffixes do NOT match.
    checkToken("const x = 1e3 + 2E-4;", "1e3", "constant.numeric.float.ink");
    checkToken("const x = 1e3 + 2E-4;", "2E-4", "constant.numeric.float.ink");
    for (const invalidNum of ["1_000", "42u32", "1.5f64"]) {
        const res = grammar.tokenizeLine(`const x = ${invalidNum};`, null);
        const numTok = res.tokens.find((t) => t.scopes.some((s) => s.startsWith("constant.numeric.")));
        assert.equal(numTok, undefined, `forbidden numeric literal '${invalidNum}' must not highlight as valid number`);
    }
    // 4. Raw char literals and raw string left-boundary checks.
    checkToken("const c = r'\\';", "r'\\'", "string.quoted.single.raw.ink");
    {
        const line = 'xr"abc"';
        const res = grammar.tokenizeLine(line, null);
        const rawTok = res.tokens.find((t) => t.scopes.includes("string.quoted.double.raw.ink"));
        assert.equal(rawTok, undefined, 'xr"abc" must not highlight as raw string');
    }

    registry.dispose();
}

verify().catch(error => {
    console.error(error);
    process.exitCode = 1;
});
