'use strict';

const cp = require('child_process');
const fs = require('fs');
const os = require('os');
const path = require('path');

/**
 * Locate the `enlng` binary from user config, PATH, or default Enlangg install folders.
 */
function findEnlngBinary(configuredPath) {
    if (configuredPath && typeof configuredPath === 'string' && configuredPath.trim()) {
        const p = configuredPath.trim();
        if (fs.existsSync(p)) return p;
        return p;
    }

    const isWin = process.platform === 'win32';
    const exeName = isWin ? 'enlng.exe' : 'enlng';
    const pathEnv = process.env.PATH || '';
    for (const dir of pathEnv.split(path.delimiter)) {
        if (!dir) continue;
        const candidate = path.join(dir.replace(/^"|"$/g, ''), exeName);
        if (fs.existsSync(candidate)) return candidate;
    }

    if (isWin) {
        const localApp = process.env.LOCALAPPDATA || path.join(os.homedir(), 'AppData', 'Local');
        const winDefault = path.join(localApp, 'Programs', 'Enlangg', 'bin', 'enlng.exe');
        if (fs.existsSync(winDefault)) return winDefault;
    } else {
        const home = os.homedir();
        const candidates = [
            path.join(home, '.enlangg', 'bin', 'enlng'),
            path.join(home, '.local', 'bin', 'enlng'),
            '/usr/local/bin/enlng',
            '/usr/local/enlangg/bin/enlng'
        ];
        for (const c of candidates) {
            if (fs.existsSync(c)) return c;
        }
    }
    return null;
}

/**
 * Pure-Node JSON-RPC 2.0 stdio client for `enlng lsp`.
 */
class EnlngLspClient {
    constructor(binPath, options = {}) {
        this.binPath = binPath;
        this.args = options.args || ['lsp'];
        this.cwd = options.cwd || undefined;
        this.requestTimeoutMs = options.requestTimeoutMs || 5000;
        this.proc = null;
        this.nextId = 1;
        this.pending = new Map();
        this.buffer = Buffer.alloc(0);
        this.diagnosticsHandler = null;
        this.exitHandler = null;
        this.initialized = false;
        this.serverInfo = null;
        this.capabilities = null;
    }

    onDiagnostics(fn) {
        this.diagnosticsHandler = fn;
    }

    onExit(fn) {
        this.exitHandler = fn;
    }

    start() {
        if (this.proc) return;
        this.proc = cp.spawn(this.binPath, this.args, {
            cwd: this.cwd,
            stdio: ['pipe', 'pipe', 'pipe']
        });

        this.proc.stdout.on('data', (chunk) => this._onData(chunk));
        this.proc.on('error', (err) => {
            this._rejectAll(err);
            this.proc = null;
            this.initialized = false;
            if (this.exitHandler) this.exitHandler(-1, err);
        });
        this.proc.on('close', (code) => {
            this._rejectAll(new Error(`enlng lsp exited with code ${code}`));
            this.proc = null;
            this.initialized = false;
            if (this.exitHandler) this.exitHandler(code, null);
        });
    }

    _rejectAll(err) {
        for (const [, entry] of this.pending) {
            clearTimeout(entry.timer);
            entry.reject(err);
        }
        this.pending.clear();
    }

    _writeMessage(obj) {
        if (!this.proc || !this.proc.stdin || this.proc.stdin.destroyed) {
            throw new Error('enlng lsp process is not running');
        }
        const json = JSON.stringify(obj);
        const body = Buffer.from(json, 'utf8');
        const header = Buffer.from(`Content-Length: ${body.length}\r\n\r\n`, 'ascii');
        this.proc.stdin.write(Buffer.concat([header, body]));
    }

    _onData(chunk) {
        this.buffer = Buffer.concat([this.buffer, chunk]);
        for (;;) {
            const sepCrLf = this.buffer.indexOf('\r\n\r\n');
            const sepLf = this.buffer.indexOf('\n\n');
            let sepIdx = -1;
            let sepLen = 0;
            if (sepCrLf !== -1 && (sepLf === -1 || sepCrLf <= sepLf)) {
                sepIdx = sepCrLf;
                sepLen = 4;
            } else if (sepLf !== -1) {
                sepIdx = sepLf;
                sepLen = 2;
            }
            if (sepIdx === -1) return;

            const headerText = this.buffer.slice(0, sepIdx).toString('ascii');
            const match = /content-length:\s*(\d+)/i.exec(headerText);
            if (!match) {
                this.buffer = this.buffer.slice(sepIdx + sepLen);
                continue;
            }
            const length = parseInt(match[1], 10);
            const totalNeeded = sepIdx + sepLen + length;
            if (this.buffer.length < totalNeeded) return;

            const bodyText = this.buffer.slice(sepIdx + sepLen, totalNeeded).toString('utf8');
            this.buffer = this.buffer.slice(totalNeeded);

            let msg;
            try {
                msg = JSON.parse(bodyText);
            } catch (_) {
                continue;
            }
            this._dispatch(msg);
        }
    }

    _dispatch(msg) {
        if (Object.prototype.hasOwnProperty.call(msg, 'id') && msg.id !== null && msg.id !== undefined) {
            const entry = this.pending.get(msg.id);
            if (entry) {
                clearTimeout(entry.timer);
                this.pending.delete(msg.id);
                if (msg.error) {
                    entry.reject(new Error(msg.error.message || 'LSP error'));
                } else {
                    entry.resolve(msg.result);
                }
            }
            return;
        }
        if (msg.method === 'textDocument/publishDiagnostics' && this.diagnosticsHandler && msg.params) {
            this.diagnosticsHandler(msg.params);
        }
    }

    request(method, params) {
        if (!this.proc) return Promise.reject(new Error('enlng lsp not started'));
        const id = this.nextId++;
        return new Promise((resolve, reject) => {
            const timer = setTimeout(() => {
                this.pending.delete(id);
                reject(new Error(`LSP request timed out: ${method}`));
            }, this.requestTimeoutMs);
            this.pending.set(id, { resolve, reject, timer });
            try {
                this._writeMessage({ jsonrpc: '2.0', id, method, params: params || {} });
            } catch (err) {
                clearTimeout(timer);
                this.pending.delete(id);
                reject(err);
            }
        });
    }

    notify(method, params) {
        if (!this.proc) return;
        try {
            this._writeMessage({ jsonrpc: '2.0', method, params: params || {} });
        } catch (_) {
            // ignore notification errors when shutting down
        }
    }

    async initialize(rootUri) {
        this.start();
        const res = await this.request('initialize', {
            processId: process.pid,
            rootUri: rootUri || null,
            capabilities: {
                textDocument: {
                    hover: { contentFormat: ['markdown', 'plaintext'] },
                    completion: { completionItem: { snippetSupport: false } },
                    publishDiagnostics: {}
                }
            }
        });
        this.capabilities = (res && res.capabilities) || {};
        this.serverInfo = (res && res.serverInfo) || null;
        this.initialized = true;
        this.notify('initialized', {});
        return res;
    }

    didOpen(uri, languageId, version, text) {
        this.notify('textDocument/didOpen', {
            textDocument: { uri, languageId, version, text }
        });
    }

    didChange(uri, version, text) {
        this.notify('textDocument/didChange', {
            textDocument: { uri, version },
            contentChanges: [{ text }]
        });
    }

    didSave(uri, text) {
        this.notify('textDocument/didSave', {
            textDocument: { uri },
            text
        });
    }

    didClose(uri) {
        this.notify('textDocument/didClose', {
            textDocument: { uri }
        });
    }

    hover(uri, line, character) {
        return this.request('textDocument/hover', {
            textDocument: { uri },
            position: { line, character }
        });
    }

    completion(uri, line, character) {
        return this.request('textDocument/completion', {
            textDocument: { uri },
            position: { line, character }
        });
    }

    definition(uri, line, character) {
        return this.request('textDocument/definition', {
            textDocument: { uri },
            position: { line, character }
        });
    }

    documentSymbol(uri) {
        return this.request('textDocument/documentSymbol', {
            textDocument: { uri }
        });
    }

    async stop() {
        if (!this.proc) return;
        try {
            await Promise.race([
                this.request('shutdown', null),
                new Promise((resolve) => setTimeout(resolve, 1000))
            ]);
            this.notify('exit', null);
        } catch (_) {
            // force close below if needed
        }
        if (this.proc) {
            const p = this.proc;
            this.proc = null;
            this.initialized = false;
            setTimeout(() => {
                try { p.kill(); } catch (_) {}
            }, 150);
        }
    }
}

module.exports = {
    EnlngLspClient,
    findEnlngBinary
};
