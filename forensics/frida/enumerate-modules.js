// enumerate-modules: Lists the native modules loaded in the process, and the exports of one module, marking JNI entry points (Java_* and JNI_OnLoad).
// Observation only: it reads the module list and export tables; it loads, calls and changes nothing.
// Output: one JSON object per line, {t, kind, data}: "module" per module, "export" per export, then "summary".
// @param module  module to list the exports of, e.g. libnative-lib.so (default: modules only)
// @param filter  regular expression on module names and paths to list, case-insensitive (default: every module)
// @param limit   most exports to list (default 5000); the summary still counts every one
// @param wait    seconds to wait for the module to be loaded when it is not yet (default 10)
'use strict';

const P = (typeof NEBULA_PARAMS === 'object' && NEBULA_PARAMS !== null) ? NEBULA_PARAMS : {};

function emit(kind, data) {
    console.log(JSON.stringify({ t: new Date().toISOString(), kind: kind, data: data }));
}

const limit = typeof P.limit === 'number' && P.limit > 0 ? P.limit : 5000;
const waitSeconds = typeof P.wait === 'number' && P.wait >= 0 ? P.wait : 10;

function listModules() {
    let re = null;
    if (typeof P.filter === 'string' && P.filter !== '') {
        try {
            re = new RegExp(P.filter, 'i');
        } catch (e) {
            emit('error', { message: 'filter is not a regular expression: ' + e.message });
            return 0;
        }
    }
    let n = 0;
    Process.enumerateModules().forEach(function (m) {
        if (re !== null && !re.test(m.name) && !re.test(m.path)) return;
        n++;
        emit('module', { name: m.name, base: m.base.toString(), size: m.size, path: m.path });
    });
    return n;
}

function isJni(name) {
    return name.indexOf('Java_') === 0 || name === 'JNI_OnLoad' || name === 'JNI_OnUnload';
}

function listExports(mod) {
    let total = 0;
    let functions = 0;
    let variables = 0;
    let jni = 0;
    let onLoad = false;
    mod.enumerateExports().forEach(function (e) {
        total++;
        if (e.type === 'function') functions++;
        else variables++;
        const j = isJni(e.name);
        if (j) jni++;
        if (e.name === 'JNI_OnLoad') onLoad = true;
        if (total <= limit) emit('export', { module: mod.name, name: e.name, type: e.type, address: e.address.toString(), jni: j });
    });
    emit('summary', { module: mod.name, path: mod.path, base: mod.base.toString(), exports: total, functions: functions,
                      variables: variables, jni_exports: jni, jni_onload: onLoad, listed: Math.min(total, limit),
                      truncated: Math.max(0, total - limit) });
}

function main() {
    emit('summary', { modules: listModules() });
    if (typeof P.module !== 'string' || P.module === '') return;
    const started = Date.now();
    const look = function () {
        const mod = Process.findModuleByName(P.module);
        if (mod !== null) {
            listExports(mod);
            return true;
        }
        if (Date.now() - started >= waitSeconds * 1000) {
            emit('error', { message: P.module + ' is not loaded after ' + waitSeconds + ' s (enumerate-modules without module lists what is)' });
            return true;
        }
        return false;
    };
    if (look()) return;
    const timer = setInterval(function () {
        if (look()) clearInterval(timer);
    }, 500);
}

main();
