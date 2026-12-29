const assert = require("node:assert/strict");
const fs = require("node:fs/promises");
const oniguruma = require("vscode-oniguruma");
const { Registry } = require("vscode-textmate");

async function verify() {
    const wasm = await fs.readFile(require.resolve("vscode-oniguruma/release/onig.wasm"));
    await oniguruma.loadWASM(wasm);
    const registry = new Registry({
        onigLib: Promise.resolve(oniguruma),
        loadGrammar: async (scopeName) => ({ scopeName, patterns: [{ match: "[0-9]+", name: "constant.numeric" }] })
    });
    const grammar = await registry.loadGrammar("source.probe");
    assert.equal(grammar.tokenizeLine("123", null).tokens[0].scopes.at(-1), "constant.numeric");
    registry.dispose();
}

verify().catch(error => {
    console.error(error);
    process.exitCode = 1;
});
