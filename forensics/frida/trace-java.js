// trace-java: Logs calls to Java methods (arguments, return value or exception, thread, optional backtrace) in the classes that match.
// Observation only: each hook calls the original method with the same arguments and returns its result unchanged;
// an exception the method throws is rethrown as it was. Classes are only looked up among those already loaded (the
// script never loads or initializes one), and loaded classes are looked for again for `rescan` seconds.
// Describing a value never runs the app's code: an object is named by its runtime class; only JDK value types
// (String, boxed numbers, UUID, BigDecimal...) are shown by their toString(), enums by their name and the JDK's own
// collections and maps by their size. A call this script makes while it describes another (a traced class that the
// description itself touches) is let through and not logged.
// Output: one JSON object per line, {t, kind, data}: "hooked" per method, "call" per call, "scan" after each look.
// frida.stop acquires the log as written as evidence and leaves in the session folder a copy in which the arguments
// and return values of credential methods (login, getToken, SecretKeySpec...) are masked.
// @param classes    class names or globs, e.g. ["com.example.net.*", "com.example.auth.Session"] (required)
// @param methods    method name globs (default ["*"]); "$init" adds the constructors
// @param backtrace  include the Java stack of each call (default false)
// @param max_len    longest argument or return text kept before it is cut (default 300)
// @param rescan     seconds to keep looking for matching classes that load later (default 30)
// @param max_hooks  most method overloads to hook (default 500)
'use strict';

const P = (typeof NEBULA_PARAMS === 'object' && NEBULA_PARAMS !== null) ? NEBULA_PARAMS : {};

function emit(kind, data) {
    console.log(JSON.stringify({ t: new Date().toISOString(), kind: kind, data: data }));
}

function list(v) {
    if (Array.isArray(v)) return v.map(String).filter(function (s) { return s !== ''; });
    if (typeof v === 'string' && v !== '') return v.split(',').map(function (s) { return s.trim(); }).filter(function (s) { return s !== ''; });
    return [];
}

function globToRegExp(glob) {
    const parts = String(glob).split('*').map(function (s) { return s.replace(/[.+?^${}()|[\]\\]/g, '\\$&'); });
    return new RegExp('^' + parts.join('.*') + '$');
}

const classGlobs = list(P.classes);
const methodGlobs = list(P.methods).length ? list(P.methods) : ['*'];
const classRes = classGlobs.map(globToRegExp);
const methodRes = methodGlobs.map(globToRegExp);
const withConstructors = methodGlobs.indexOf('$init') >= 0;
const maxLen = typeof P.max_len === 'number' && P.max_len > 0 ? P.max_len : 300;
const maxHooks = typeof P.max_hooks === 'number' && P.max_hooks > 0 ? P.max_hooks : 500;
const rescanSeconds = typeof P.rescan === 'number' && P.rescan >= 0 ? P.rescan : 30;
// JDK value types, by runtime class (never the declared type: a java.util.List argument may be an app's list of app
// objects, whose toString() is the app's code): their toString() is the JDK's own and says what the value is
const VALUE_TYPES = new Set(['java.lang.String', 'java.lang.Integer', 'java.lang.Long', 'java.lang.Short', 'java.lang.Byte',
    'java.lang.Double', 'java.lang.Float', 'java.lang.Boolean', 'java.lang.Character', 'java.lang.StringBuilder',
    'java.lang.StringBuffer', 'java.util.UUID', 'java.math.BigInteger', 'java.math.BigDecimal', 'java.net.URI', 'java.io.File']);
// JDK collections and maps whose size() counts their own elements (not wrappers that ask another collection, which may
// be the app's)
const SIZED = new Set(['java.util.ArrayList', 'java.util.LinkedList', 'java.util.HashMap', 'java.util.LinkedHashMap',
    'java.util.TreeMap', 'java.util.HashSet', 'java.util.LinkedHashSet', 'java.util.TreeSet', 'java.util.ArrayDeque',
    'java.util.Vector', 'java.util.Stack', 'java.util.Hashtable', 'java.util.concurrent.ConcurrentHashMap',
    'java.util.concurrent.CopyOnWriteArrayList']);

const hookedClasses = {};
let hookCount = 0;
let limitReported = false;
let ThreadClass = null;
let ObjectClass = null;
let EnumClass = null;
// threads on which this script is describing a call: a traced method called meanwhile is the script's doing, not the app's
const busy = {};

function cut(s) {
    s = String(s);
    return s.length > maxLen ? s.substring(0, maxLen) + '…(+' + (s.length - maxLen) + ')' : s;
}

function hexOf(bytes, n) {
    let out = '';
    for (let i = 0; i < Math.min(n, bytes.length); i++) out += ('0' + (bytes[i] & 0xff).toString(16)).slice(-2);
    return out;
}

function threadId() {
    return typeof Process !== 'undefined' ? Process.getCurrentThreadId() : 0;
}

// The class an object really is (Object.getClass(), which no app can override), or null
function runtimeClass(v) {
    try {
        if (ObjectClass === null) ObjectClass = Java.use('java.lang.Object');
        return String(Java.cast(v, ObjectClass).getClass().getName());
    } catch (e) {
        return null;
    }
}

function isEnum(v) {
    try {
        if (EnumClass === null) EnumClass = Java.use('java.lang.Enum');
        return EnumClass.class.isInstance(v) === true;
    } catch (e) {
        return false;
    }
}

// A value as text for the log, without running app code: see the header
function describe(v, depth) {
    if (v === null || v === undefined) return null;
    const t = typeof v;
    if (t === 'string') return cut(v);
    if (t === 'number' || t === 'boolean') return v;
    try {
        if (v.$className === undefined) {
            if (typeof v.length === 'number') {
                // a Java array: primitive arrays come as numbers (byte[] shown as hex), object arrays item by item
                if (v.length > 0 && typeof v[0] === 'number') return { array: v.length, hex: hexOf(v, 64) };
                if (depth >= 2) return { array: v.length };
                const items = [];
                for (let i = 0; i < Math.min(v.length, 8); i++) items.push(describe(v[i], depth + 1));
                return { array: v.length, items: items };
            }
            return cut(String(v));   // a value of Frida's own (Int64): no Java code runs
        }
        const cls = runtimeClass(v);
        if (cls === null) return '<' + v.$className + '>';
        if (VALUE_TYPES.has(cls)) return cut(Java.cast(v, ObjectClass).toString());
        // Enum.name() is final: the constant's name, whatever the enum's own code does
        if (isEnum(v)) return { class: cls, name: String(Java.cast(v, EnumClass).name()) };
        if (SIZED.has(cls)) return { class: cls, size: Java.cast(v, Java.use(cls)).size() };
        return '<' + cls + '>';
    } catch (e) {
        return '<unreadable: ' + cut(String(e)) + '>';
    }
}

function threadName() {
    try {
        if (ThreadClass === null) ThreadClass = Java.use('java.lang.Thread');
        return ThreadClass.currentThread().getName();
    } catch (e) {
        return null;
    }
}

function javaStack() {
    try {
        const text = Java.use('android.util.Log').getStackTraceString(Java.use('java.lang.Exception').$new());
        return text.split('\n').slice(1, 31).map(function (l) { return l.trim(); }).filter(function (l) { return l !== ''; });
    } catch (e) {
        return null;
    }
}

function hookOverload(cls, name, overload) {
    if (hookCount >= maxHooks) {
        if (!limitReported) {
            emit('limit', { max_hooks: maxHooks, message: 'max_hooks reached: narrow classes or methods, or raise max_hooks' });
            limitReported = true;
        }
        return;
    }
    const types = overload.argumentTypes.map(function (a) { return a.className; });
    const signature = cls + '.' + name + '(' + types.join(', ') + ')';
    const returnsValue = overload.returnType.className !== 'void';
    overload.implementation = function () {
        const tid = threadId();
        if (busy[tid]) return overload.apply(this, arguments);   // called while this script describes a call
        const call = { method: signature };
        const args = arguments;
        busy[tid] = true;
        try {
            call.thread = threadName();
            call.args = Array.prototype.map.call(args, function (a) { return describe(a, 0); });
            if (P.backtrace === true) call.backtrace = javaStack();
        } finally {
            delete busy[tid];
        }
        let result;
        try {
            result = overload.apply(this, args);
        } catch (e) {
            call.exception = cut(String(e));
            emit('call', call);
            throw e;
        }
        if (returnsValue) {
            busy[tid] = true;
            try {
                call.ret = describe(result, 0);
            } finally {
                delete busy[tid];
            }
        }
        emit('call', call);
        return result;
    };
    hookCount++;
    emit('hooked', { method: signature });
}

function hookClass(cls, wrapper) {
    let declared;
    try {
        declared = wrapper.class.getDeclaredMethods();
    } catch (e) {
        emit('error', { class: cls, message: 'cannot list methods: ' + cut(String(e)) });
        return;
    }
    const names = {};
    for (let i = 0; i < declared.length; i++) names[declared[i].getName()] = true;
    if (withConstructors) names.$init = true;
    Object.keys(names).forEach(function (name) {
        if (name !== '$init' && !methodRes.some(function (r) { return r.test(name); })) return;
        let overloads;
        try {
            overloads = wrapper[name].overloads;
        } catch (e) {
            return;   // a name the wrapper exposes as a field, or a synthetic method
        }
        if (!overloads) return;
        overloads.forEach(function (o) { hookOverload(cls, name, o); });
    });
}

// The class as the runtime already has it: the app's class loader first, then any other loader (a DEX the app loads later).
function resolve(cls) {
    try {
        return Java.use(cls);
    } catch (e) {
        const loaders = Java.enumerateClassLoadersSync();
        for (let i = 0; i < loaders.length; i++) {
            try {
                return Java.ClassFactory.get(loaders[i]).use(cls);
            } catch (e2) {
                // not this loader
            }
        }
    }
    return null;
}

function scan() {
    const found = [];
    Java.enumerateLoadedClasses({
        onMatch: function (name) {
            if (hookedClasses[name]) return;
            if (classRes.some(function (r) { return r.test(name); })) found.push(name);
        },
        onComplete: function () {
            found.forEach(function (cls) {
                hookedClasses[cls] = true;
                const w = resolve(cls);
                if (w === null) emit('error', { class: cls, message: 'loaded, but not reachable through any class loader' });
                else hookClass(cls, w);
            });
            emit('scan', { classes: Object.keys(hookedClasses).length, hooks: hookCount, new_classes: found.length });
        }
    });
}

function main() {
    if (typeof Java === 'undefined' || !Java.available) {
        emit('error', { message: 'no Java runtime in this process (not an Android app, or this frida has no Java bridge)' });
        return;
    }
    if (classRes.length === 0) {
        emit('error', { message: 'NEBULA_PARAMS.classes is required: class names or globs, e.g. ["com.example.net.*"]' });
        return;
    }
    if (P.tostring !== undefined)
        emit('warning', { message: 'tostring is not supported: calling toString() would run the app\'s code; objects are described by class' });
    Java.perform(function () {
        scan();
        const every = 5;
        let elapsed = 0;
        if (rescanSeconds > 0) {
            const timer = setInterval(function () {
                elapsed += every;
                Java.perform(scan);
                if (elapsed >= rescanSeconds) clearInterval(timer);
            }, every * 1000);
        }
    });
}

main();
