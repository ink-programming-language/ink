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
    checkToken("const f: func_ptr(i32) -> bool = nullptr;", "func_ptr", "keyword.declaration.ink");
    checkToken("const f: func_ptr(i32) -> bool = nullptr;", "nullptr", "constant.language.ink");

    registry.dispose();
}

verify().catch(error => {
    console.error(error);
    process.exitCode = 1;
});
