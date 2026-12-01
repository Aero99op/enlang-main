'use strict';

/**
 * Official VS Code Extension for Enlangg.
 * Wires `.enlng` directly to the real `enlng lsp` language server for live
 * diagnostics, hover documentation, completions, go-to-definition, and
 * document symbols, plus Run / Build / Debug / Test / Package commands.
 */

const vscode = require('vscode');
const cp = require('child_process');
const path = require('path');
const { EnlngLspClient, findEnlngBinary } = require('./lsp-client');

let enlangTerminal = null;
let diagnosticCollection = null;
let lspClient = null;
let lspReady = false;
let resolvedEnlngBin = null;
let warnedMissingBinary = false;

const ENLANG_LANGUAGES = ['enlang', 'enlangf', 'enlangd', 'enlgs', 'enlgm', 'enlgdb'];

const HOVER_FALLBACK_DOCS = {
    'remember': '### `remember <var> as <value>`\nDeclares a mutable variable.\n\n```enlng\nremember counter as 0\ncounter increases by 1\n```',
    'freeze': '### `freeze <CONST> as <value>`\nDeclares an immutable constant or frozen collection.\n\n```enlng\nfreeze PI as 3.14159\n```',
    'when': '### `when <condition>:` / `when <val> is:`\nNatural English conditional block.\n\n```enlng\nwhen score >= 90:\n    show "Grade: A"\n```',
    'otherwise': '### `otherwise:` / `otherwise when <condition>:`\nAlternative branch for `when` conditionals.',
    'for': '### `for each pair in <list>:` / `for each <item> in <coll>:` / `for <i> from <a> to <b>:`\nLoop construct.',
    'repeat': '### `repeat while <cond>:` / `repeat until <cond>:` / `repeat <N> times:`\nLoop construct.',
    'pair': '### `pair`\nSpatial primitive inside `for each pair in <list>:` (`pair.left`, `pair.right`, `swap pair`).',
    'swap': '### `swap <a> with <b>` / `swap pair`\nSwaps two variables, list items, or the current spatial pair.',
    'show': '### `show <expr...>`\nPrints one or more values separated by spaces.',
    'give': '### `give <expr>`\nReturns a value from a function.',
    'function': '### `function <name> with <args...>:`\nDefines a function.',
    'class': '### `class <Name> inherits from <Parent>:`\nDefines a class.',
    'method': '### `method <name> with <args...>:`\nDefines a method on a class.',
    'tell': '### `tell <object> to <method> with <args...>`\nCalls a method on an object.',
    'ask': '### `ask <object> to <method>` / `ask "<prompt>"`\nCalls a method or reads a line of input from the user.',
    'use': '### `use "<module>"`\nLoads an `.enlng` file, standard library (such as `"lib_math.enlng"`), or installed package.',
    'check': '### `check that <var> is a <kind>` / `check(cond, msg)`\nChecks a parameter kind or runtime invariant.',
    'try': '### `try:` ... `on error as err:`\nCatches runtime errors or `fail "..."`.'
};

function getTerminal() {
    if (!enlangTerminal || enlangTerminal.exitStatus !== undefined) {
        enlangTerminal = vscode.window.createTerminal('Enlangg');
    }
    return enlangTerminal;
}

function getEnlngBin() {
    const cfg = vscode.workspace.getConfiguration('enlang');
    const custom = cfg.get('executablePath', '');
    resolvedEnlngBin = findEnlngBinary(custom);
    return resolvedEnlngBin;
}

function isCoreEnlngDoc(doc) {
    return doc && doc.languageId === 'enlang';
}

function lspRangeToVsRange(r) {
    if (!r || !r.start || !r.end) return new vscode.Range(0, 0, 0, 0);
    return new vscode.Range(
        Math.max(0, r.start.line || 0),
        Math.max(0, r.start.character || 0),
        Math.max(0, r.end.line || 0),
        Math.max(0, r.end.character || 0)
    );
}

function toLspSeverity(sev) {
    if (sev === 1) return vscode.DiagnosticSeverity.Error;
    if (sev === 2) return vscode.DiagnosticSeverity.Warning;
    if (sev === 3) return vscode.DiagnosticSeverity.Information;
    if (sev === 4) return vscode.DiagnosticSeverity.Hint;
    return vscode.DiagnosticSeverity.Error;
}

function mapLspCompletionKind(kind) {
    const k = vscode.CompletionItemKind;
    switch (kind) {
        case 2: return k.Method;
        case 3: return k.Function;
        case 6: return k.Variable;
        case 7: return k.Class;
        case 9: return k.Module;
        case 14: return k.Keyword;
        default: return k.Text;
    }
}

function mapLspSymbolKind(kind) {
    const sk = vscode.SymbolKind;
    switch (kind) {
        case 5: return sk.Class;
        case 12: return sk.Function;
        case 13: return sk.Variable;
        default: return sk.Function;
    }
}

function validateDocumentFallback(document) {
    if (!diagnosticCollection) return;
    const diagnostics = [];
    const text = document.getText();
    const lines = text.split(/\r?\n/);

    const BLOCK_HEADERS = [
        'when', 'if', 'while', 'repeat while', 'repeat until', 'until',
        'otherwise when', 'else if', 'elif', 'otherwise', 'else',
        'function', 'define function', 'def', 'procedure', 'routine',
        'for', 'blueprint', 'class', 'method', 'try', 'on error', 'run together'
    ];

    for (let i = 0; i < lines.length; i++) {
        const line = lines[i];
        const trimmed = line.trim();
        if (!trimmed || trimmed.startsWith('#')) continue;
        const commentIdx = trimmed.indexOf('#');
        const codePart = commentIdx !== -1 ? trimmed.slice(0, commentIdx).trimEnd() : trimmed;

        for (const bkw of BLOCK_HEADERS) {
            if (codePart === bkw || codePart.toLowerCase().startsWith(bkw + ' ')) {
                if (!codePart.endsWith(':')) {
                    const startChar = line.indexOf(trimmed);
                    const diag = new vscode.Diagnostic(
                        new vscode.Range(i, startChar, i, line.length),
                        `Missing ':' at end of '${bkw}' block header.`,
                        vscode.DiagnosticSeverity.Error
                    );
                    diag.source = 'enlangg';
                    diagnostics.push(diag);
                }
                break;
            }
        }
    }
    diagnosticCollection.set(document.uri, diagnostics);
}

async function startLspClient(context) {
    const cfg = vscode.workspace.getConfiguration('enlang');
    if (!cfg.get('enableLsp', true)) return;

    const bin = getEnlngBin();
    if (!bin) {
        if (!warnedMissingBinary) {
            warnedMissingBinary = true;
            vscode.window.showInformationMessage(
                'Enlangg: `enlng` binary not found on PATH. Install Enlangg or set `enlang.executablePath` for live LSP diagnostics and completions.'
            );
        }
        return;
    }

    const rootFolder = (vscode.workspace.workspaceFolders && vscode.workspace.workspaceFolders[0])
        ? vscode.workspace.workspaceFolders[0].uri.toString()
        : null;

    lspClient = new EnlngLspClient(bin, { args: ['lsp'] });
    lspClient.onDiagnostics((params) => {
        if (!diagnosticCollection || !params.uri) return;
        try {
            const uri = vscode.Uri.parse(params.uri);
            const items = (params.diagnostics || []).map((d) => {
                const diag = new vscode.Diagnostic(
                    lspRangeToVsRange(d.range),
                    d.message || 'Syntax error',
                    toLspSeverity(d.severity)
                );
                diag.source = d.source || 'enlng';
                return diag;
            });
            diagnosticCollection.set(uri, items);
        } catch (_) {
            // ignore malformed URI
        }
    });
    lspClient.onExit(() => {
        lspReady = false;
    });

    try {
        await lspClient.initialize(rootFolder);
        lspReady = true;
        for (const doc of vscode.workspace.textDocuments) {
            if (isCoreEnlngDoc(doc)) {
                lspClient.didOpen(doc.uri.toString(), doc.languageId, doc.version, doc.getText());
            }
        }
    } catch (err) {
        lspReady = false;
        lspClient = null;
        if (context && context.extensionMode === vscode.ExtensionMode.Development) {
            console.warn('[enlangg] LSP failed to start:', err.message);
        }
    }
}

function activate(context) {
    diagnosticCollection = vscode.languages.createDiagnosticCollection('enlang');
    context.subscriptions.push(diagnosticCollection);

    startLspClient(context);

    vscode.workspace.onDidOpenTextDocument((doc) => {
        if (isCoreEnlngDoc(doc)) {
            if (lspReady && lspClient) {
                lspClient.didOpen(doc.uri.toString(), doc.languageId, doc.version, doc.getText());
            } else {
                validateDocumentFallback(doc);
            }
        }
    }, null, context.subscriptions);

    vscode.workspace.onDidChangeTextDocument((e) => {
        if (isCoreEnlngDoc(e.document)) {
            if (lspReady && lspClient) {
                lspClient.didChange(e.document.uri.toString(), e.document.version, e.document.getText());
            } else {
                validateDocumentFallback(e.document);
            }
        }
    }, null, context.subscriptions);

    vscode.workspace.onDidSaveTextDocument((doc) => {
        if (isCoreEnlngDoc(doc) && lspReady && lspClient) {
            lspClient.didSave(doc.uri.toString(), doc.getText());
        }
    }, null, context.subscriptions);

    vscode.workspace.onDidCloseTextDocument((doc) => {
        if (isCoreEnlngDoc(doc) && lspReady && lspClient) {
            lspClient.didClose(doc.uri.toString());
        }
        diagnosticCollection.delete(doc.uri);
    }, null, context.subscriptions);

    // Formatting provider (enlangg fmt)
    const formattingProvider = {
        provideDocumentFormattingEdits(document) {
            return new Promise((resolve) => {
                const text = document.getText();
                const proc = cp.spawn('enlangg', ['fmt'], { shell: true });
                let stdout = '';
                proc.stdout.on('data', (data) => { stdout += data; });
                proc.on('close', (code) => {
                    if (code === 0 && stdout.trim().length > 0) {
                        const fullRange = new vscode.Range(
                            document.positionAt(0),
                            document.positionAt(text.length)
                        );
                        resolve([vscode.TextEdit.replace(fullRange, stdout)]);
                    } else {
                        resolve([]);
                    }
                });
                proc.on('error', () => resolve([]));
                proc.stdin.write(text);
                proc.stdin.end();
            });
        }
    };
    for (const lang of ENLANG_LANGUAGES) {
        context.subscriptions.push(
            vscode.languages.registerDocumentFormattingEditProvider(lang, formattingProvider)
        );
    }

    // Hover provider -> `enlng lsp` with fallback keyword docs
    context.subscriptions.push(
        vscode.languages.registerHoverProvider(ENLANG_LANGUAGES, {
            async provideHover(document, position) {
                if (isCoreEnlngDoc(document) && lspReady && lspClient) {
                    try {
                        const res = await lspClient.hover(document.uri.toString(), position.line, position.character);
                        if (res && res.contents) {
                            const val = typeof res.contents === 'string'
                                ? res.contents
                                : (res.contents.value || '');
                            if (val) {
                                return new vscode.Hover(new vscode.MarkdownString(val));
                            }
                        }
                    } catch (_) {}
                }
                const range = document.getWordRangeAtPosition(position);
                if (!range) return null;
                const word = document.getText(range);
                if (HOVER_FALLBACK_DOCS[word]) {
                    return new vscode.Hover(new vscode.MarkdownString(HOVER_FALLBACK_DOCS[word]));
                }
                return null;
            }
        })
    );

    // Completion provider -> `enlng lsp`
    context.subscriptions.push(
        vscode.languages.registerCompletionItemProvider(ENLANG_LANGUAGES, {
            async provideCompletionItems(document, position) {
                if (isCoreEnlngDoc(document) && lspReady && lspClient) {
                    try {
                        const res = await lspClient.completion(document.uri.toString(), position.line, position.character);
                        const list = Array.isArray(res) ? res : (res && res.items) || [];
                        if (list.length > 0) {
                            return list.map((it) => {
                                const ci = new vscode.CompletionItem(it.label, mapLspCompletionKind(it.kind));
                                if (it.detail) ci.detail = it.detail;
                                return ci;
                            });
                        }
                    } catch (_) {}
                }
                return ['lib_math.enlng', 'lib_strings.enlng', 'lib_ds.enlng', 'lib_file.enlng',
                    'lib_ml.enlng', 'lib_net.enlng', 'lib_db.enlng', 'lib_time.enlng', 'lib_std.enlng']
                    .map((lib) => {
                        const item = new vscode.CompletionItem(`"${lib}"`, vscode.CompletionItemKind.Module);
                        item.detail = `Enlng Standard Library: ${lib}`;
                        return item;
                    });
            }
        }, '.', '"', ' ')
    );

    // Go-to-definition provider -> `enlng lsp`
    context.subscriptions.push(
        vscode.languages.registerDefinitionProvider('enlang', {
            async provideDefinition(document, position) {
                if (!lspReady || !lspClient) return null;
                try {
                    const res = await lspClient.definition(document.uri.toString(), position.line, position.character);
                    if (!res || !res.uri || !res.range) return null;
                    return new vscode.Location(vscode.Uri.parse(res.uri), lspRangeToVsRange(res.range));
                } catch (_) {
                    return null;
                }
            }
        })
    );

    // Document symbol outline provider -> `enlng lsp`
    context.subscriptions.push(
        vscode.languages.registerDocumentSymbolProvider('enlang', {
            async provideDocumentSymbols(document) {
                if (!lspReady || !lspClient) return [];
                try {
                    const res = await lspClient.documentSymbol(document.uri.toString());
                    if (!Array.isArray(res)) return [];
                    return res.map((sym) => new vscode.DocumentSymbol(
                        sym.name,
                        '',
                        mapLspSymbolKind(sym.kind),
                        lspRangeToVsRange(sym.range),
                        lspRangeToVsRange(sym.selectionRange || sym.range)
                    ));
                } catch (_) {
                    return [];
                }
            }
        })
    );

    // --- CLI Commands ---
    const quoteCmd = (exe) => (exe && exe.includes(' ') ? `"${exe}"` : (exe || 'enlng'));

    context.subscriptions.push(
        vscode.commands.registerCommand('enlang.runFile', async () => {
            const editor = vscode.window.activeTextEditor;
            if (!editor) return vscode.window.showWarningMessage('No active Enlangg file to run.');
            await editor.document.save();
            const filePath = editor.document.fileName;
            const term = getTerminal();
            term.show();
            if (editor.document.languageId === 'enlang') {
                const bin = quoteCmd(getEnlngBin() || 'enlng');
                term.sendText(`${bin} run "${filePath}"`);
            } else {
                term.sendText(`enlangg run "${filePath}"`);
            }
        }),

        vscode.commands.registerCommand('enlang.buildFile', async () => {
            const editor = vscode.window.activeTextEditor;
            if (!editor) return vscode.window.showWarningMessage('No active Enlangg file to build.');
            await editor.document.save();
            const filePath = editor.document.fileName;
            const term = getTerminal();
            term.show();
            if (editor.document.languageId === 'enlang') {
                const bin = quoteCmd(getEnlngBin() || 'enlng');
                const out = filePath.replace(/\.enlng$/i, '');
                term.sendText(`${bin} build "${filePath}" -o "${out}"`);
            } else {
                term.sendText(`enlangg build "${filePath}"`);
            }
        }),

        vscode.commands.registerCommand('enlang.debugFile', async () => {
            const editor = vscode.window.activeTextEditor;
            if (!editor) return vscode.window.showWarningMessage('No active .enlng file to debug.');
            await editor.document.save();
            const bin = quoteCmd(getEnlngBin() || 'enlng');
            const term = getTerminal();
            term.show();
            term.sendText(`${bin} debug "${editor.document.fileName}"`);
        }),

        vscode.commands.registerCommand('enlang.testProject', () => {
            const bin = quoteCmd(getEnlngBin() || 'enlng');
            const term = getTerminal();
            term.show();
            term.sendText(`${bin} test`);
        }),

        vscode.commands.registerCommand('enlang.formatFile', () => {
            const editor = vscode.window.activeTextEditor;
            if (!editor) return vscode.window.showWarningMessage('No active Enlangg file to format.');
            const filePath = editor.document.fileName;
            cp.exec(`enlangg fmt -w "${filePath}"`, (err, _stdout, stderr) => {
                if (err) {
                    vscode.window.showErrorMessage(`Formatting failed: ${stderr || err.message}`);
                } else {
                    vscode.window.showInformationMessage(`Formatted: ${path.basename(filePath)}`);
                }
            });
        }),

        vscode.commands.registerCommand('enlang.pkgAdd', async () => {
            const pkg = await vscode.window.showInputBox({
                prompt: 'Enter package folder, file, or git URL (for `enlng add`):',
                placeHolder: '../shared/geometry'
            });
            if (pkg && pkg.trim()) {
                const bin = quoteCmd(getEnlngBin() || 'enlng');
                const term = getTerminal();
                term.show();
                term.sendText(`${bin} add "${pkg.trim()}"`);
            }
        }),

        vscode.commands.registerCommand('enlang.pkgInstall', () => {
            const bin = quoteCmd(getEnlngBin() || 'enlng');
            const term = getTerminal();
            term.show();
            term.sendText(`${bin} install`);
        }),

        vscode.commands.registerCommand('enlang.pkgList', () => {
            const bin = quoteCmd(getEnlngBin() || 'enlng');
            const term = getTerminal();
            term.show();
            term.sendText(`${bin} packages`);
        }),

        vscode.commands.registerCommand('enlang.checkFile', () => {
            const editor = vscode.window.activeTextEditor;
            if (!editor) return vscode.window.showWarningMessage('No active Enlangg file to check.');
            if (isCoreEnlngDoc(editor.document) && lspReady && lspClient) {
                lspClient.didSave(editor.document.uri.toString(), editor.document.getText());
            } else {
                validateDocumentFallback(editor.document);
            }
            vscode.window.showInformationMessage('Enlangg syntax check requested.');
        }),

        vscode.commands.registerCommand('enlang.startRepl', () => {
            const bin = quoteCmd(getEnlngBin() || 'enlng');
            const term = getTerminal();
            term.show();
            term.sendText(bin);
        })
    );
}

async function deactivate() {
    if (lspClient) {
        await lspClient.stop();
        lspClient = null;
        lspReady = false;
    }
    if (enlangTerminal) {
        enlangTerminal.dispose();
    }
    if (diagnosticCollection) {
        diagnosticCollection.dispose();
    }
}

module.exports = {
    activate,
    deactivate
};
