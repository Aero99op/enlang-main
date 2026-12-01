'use strict';

const assert = require('assert');
const path = require('path');
const { EnlngLspClient } = require('../vscode-enlang/lsp-client');

async function main() {
    const binPath = path.resolve(process.argv[2] || path.join(__dirname, '..', 'website', 'enlng.exe'));
    const client = new EnlngLspClient(binPath, { args: ['lsp'], requestTimeoutMs: 5000 });

    const diagsByUri = new Map();
    let diagWaiters = [];
    client.onDiagnostics((params) => {
        diagsByUri.set(params.uri, params.diagnostics || []);
        const pending = diagWaiters;
        diagWaiters = [];
        for (const w of pending) w(params);
    });

    function waitForDiagnostics(uri, predicate, timeoutMs = 4000) {
        const cur = diagsByUri.get(uri);
        if (cur && predicate(cur)) return Promise.resolve(cur);
        return new Promise((resolve, reject) => {
            const timer = setTimeout(() => reject(new Error(`Timed out waiting for diagnostics on ${uri}`)), timeoutMs);
            const check = (params) => {
                if (params.uri === uri && predicate(params.diagnostics || [])) {
                    clearTimeout(timer);
                    resolve(params.diagnostics || []);
                } else {
                    diagWaiters.push(check);
                }
            };
            diagWaiters.push(check);
        });
    }

    try {
        const init = await client.initialize('file:///tmp/enlang-ws');
        assert.ok(init && init.capabilities && init.capabilities.hoverProvider, 'hoverProvider capability');
        assert.ok(init.capabilities.definitionProvider, 'definitionProvider capability');
        assert.ok(init.capabilities.documentSymbolProvider, 'documentSymbolProvider capability');
        assert.strictEqual(init.serverInfo.name, 'enlng');
        console.log('PASS  initialize handshake + serverInfo:', init.serverInfo.name, init.serverInfo.version);

        const uri = 'file:///tmp/demo.enlng';
        const validSrc = [
            'type enlng',
            '',
            'function double with x:',
            '    check that x is a number',
            '    give x times 2',
            '',
            'remember ans as double(21)',
            'show ans'
        ].join('\n');

        client.didOpen(uri, 'enlang', 1, validSrc);
        const cleanDiags = await waitForDiagnostics(uri, (d) => Array.isArray(d));
        assert.strictEqual(cleanDiags.length, 0, `expected 0 diagnostics, got ${JSON.stringify(cleanDiags)}`);
        console.log('PASS  didOpen valid document -> 0 diagnostics');

        const symbols = await client.documentSymbol(uri);
        assert.ok(Array.isArray(symbols) && symbols.some((s) => s.name === 'double'), 'documentSymbol contains double');
        console.log('PASS  documentSymbol -> found double');

        const def = await client.definition(uri, 6, 17);
        assert.ok(def && def.uri === uri && def.range.start.line === 2, `definition jumped to line ${def && def.range.start.line}`);
        console.log('PASS  definition -> double at line', def.range.start.line);

        const hov = await client.hover(uri, 2, 10);
        assert.ok(hov && hov.contents, 'hover returned contents');
        console.log('PASS  hover -> returned docs');

        const comp = await client.completion(uri, 6, 17);
        const items = Array.isArray(comp) ? comp : (comp && comp.items) || [];
        assert.ok(items.some((i) => i.label === 'double'), 'completion includes double');
        console.log('PASS  completion -> includes double');

        // Send an invalid kind call and check live diagnostic
        diagsByUri.delete(uri);
        const badSrc = validSrc.replace('double(21)', 'double("oops")');
        client.didSave(uri, badSrc);
        const badDiags = await waitForDiagnostics(uri, (d) => d.length > 0);
        assert.ok(badDiags.length > 0 && /number/i.test(badDiags[0].message), `expected kind error diagnostic, got ${JSON.stringify(badDiags)}`);
        console.log('PASS  didSave invalid kind -> diagnostic:', badDiags[0].message);

        client.didClose(uri);
        console.log('\nall passed');
    } finally {
        await client.stop();
    }
}

main().catch((err) => {
    console.error('FAIL:', err);
    process.exit(1);
});
