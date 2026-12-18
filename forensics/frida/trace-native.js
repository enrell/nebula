// trace-native: Logs calls to the exported functions of a module that match a pattern: arguments as pointers (with a guarded C-string read), return value, thread, optional backtrace.
// Observation only: Interceptor.attach reads arguments and return values and never replaces them; memory is read
// only where the address lies in a readable mapping.
// Output: one JSON object per line, {t, kind, data}: "hooked" per function, "call" per call.
// @param module     module whose exports to trace, e.g. libnative-lib.so (required)
// @param pattern    glob on export names (default "*"; "Java_*" for JNI methods)
// @param args       how many arguments to show (default 4)
// @param strings    try to read each argument as a C string (default true)
// @param max_len    longest C string kept (default 256)
// @param backtrace  include the native backtrace of each call (default false)
// @param max_hooks  most functions to hook (default 200)
// @param wait       seconds to wait for the module to be loaded when it is not yet (default 30)
'use strict';

const P = (typeof NEBULA_PARAMS === 'object' && NEBULA_PARAMS !== null) ? NEBULA_PARAMS : {};

function emit(kind, data) {
    console.log(JSON.stringify({ t: new Date().toISOString(), kind: kind, data: data }));
}

function globToRegExp(glob) {
    const parts = String(glob).split('*').map(function (s) { return s.replace(/[.+?^${}()|[\]\\]/g, '\\$&'); });
    return new RegExp('^' + parts.join('.*') + '$');
}

const nameRe = globToRegExp(typeof P.pattern === 'string' && P.pattern !== '' ? P.pattern : '*');
const nArgs = typeof P.args === 'number' && P.args >= 0 ? Math.min(P.args, 16) : 4;
const readStrings = P.strings !== false;
const maxLen = typeof P.max_len === 'number' && P.max_len > 0 ? P.max_len : 256;
const maxHooks = typeof P.max_hooks === 'number' && P.max_hooks > 0 ? P.max_hooks : 200;
const waitSeconds = typeof P.wait === 'number' && P.wait >= 0 ? P.wait : 30;

// Only where the address is mapped readable, so a pointer-sized integer is never dereferenced blindly.
function readable(p) {
    try {
        if (p.isNull()) return false;
        const range = Process.findRangeByAddress(p);
        return range !== null && range.protection.charAt(0) === 'r';
    } catch (e) {
        return false;
    }
}

function cString(p) {
    try {
        const s = p.readCString(maxLen);
        if (s === null || s.length === 0) return null;
        // binary data read as text is noise: keep it only when it is mostly printable
        let printable = 0;
        for (let i = 0; i < s.length; i++) {
            const c = s.charCodeAt(i);
            if ((c >= 0x20 && c < 0x7f) || c === 0x09 || c === 0x0a || c === 0x0d || c > 0x9f) printable++;
        }
        return printable / s.length >= 0.9 ? s : null;
    } catch (e) {
        return null;
    }
}

function trace(mod) {
    let hooks = 0;
    let matched = 0;
    mod.enumerateExports().forEach(function (e) {
        if (e.type !== 'function' || !nameRe.test(e.name)) return;
        matched++;
        if (hooks >= maxHooks) return;
        try {
            Interceptor.attach(e.address, {
                onEnter: function (args) {
                    const call = { fn: e.name, module: mod.name, thread: this.threadId, args: [] };
                    for (let i = 0; i < nArgs; i++) {
                        const a = args[i];
                        const item = { ptr: a.toString() };
                        if (readStrings && readable(a)) {
                            const s = cString(a);
                            if (s !== null) item.str = s;
                        }
                        call.args.push(item);
                    }
                    if (P.backtrace === true) {
                        try {
                            call.backtrace = Thread.backtrace(this.context, Backtracer.ACCURATE).slice(0, 16)
                                .map(function (a) { return DebugSymbol.fromAddress(a).toString(); });
                        } catch (err) {
                            call.backtrace = null;
                        }
                    }
                    this.nebulaCall = call;
                },
                onLeave: function (retval) {
                    const call = this.nebulaCall;
                    if (!call) return;
                    call.ret = retval.toString();
                    emit('call', call);
                }
            });
            hooks++;
            emit('hooked', { fn: e.name, module: mod.name, address: e.address.toString() });
        } catch (err) {
            emit('error', { fn: e.name, message: String(err) });
        }
    });
    emit('summary', { module: mod.name, matched: matched, hooked: hooks, truncated: Math.max(0, matched - hooks), pattern: nameRe.source });
}

function main() {
    if (typeof P.module !== 'string' || P.module === '') {
        emit('error', { message: 'NEBULA_PARAMS.module is required, e.g. "libnative-lib.so" (enumerate-modules lists them)' });
        return;
    }
    const started = Date.now();
    const look = function () {
        const mod = Process.findModuleByName(P.module);
        if (mod !== null) {
            trace(mod);
            return true;
        }
        if (Date.now() - started >= waitSeconds * 1000) {
            emit('error', { message: P.module + ' is not loaded after ' + waitSeconds + ' s' });
            return true;
        }
        return false;
    };
    if (look()) return;
    const timer = setInterval(function () {
        if (look()) clearInterval(timer);
    }, 250);
}

main();
