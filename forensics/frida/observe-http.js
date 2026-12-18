// observe-http: Logs the HTTP requests the app makes through java.net.URL / HttpURLConnection and OkHttp 3/4: method, URL and header names.
// Observation only: each hook reads the request, then calls the original method with the same arguments and returns
// its result unchanged; a failure to read is logged and never reaches the app. Header values are logged only when
// `values` is true (they often carry credentials); bodies are not: record them with the proxy (proxy.start).
// Headers that OkHttp interceptors add after newCall are not seen here: the proxy capture has the request as sent.
// Output: one JSON object per line, {t, kind, data}: "hooks" once, then "http" per request: {via, method, url,
// header_names: [name, ...]}, or with `values` {..., headers: [[name, value], ...]}. frida.stop acquires the log as
// written as evidence and leaves in the session folder a copy with credential values masked.
// @param values   include header values (default false: names only)
// @param max_len  longest URL kept before it is cut (default 2000)
'use strict';

const P = (typeof NEBULA_PARAMS === 'object' && NEBULA_PARAMS !== null) ? NEBULA_PARAMS : {};

function emit(kind, data) {
    console.log(JSON.stringify({ t: new Date().toISOString(), kind: kind, data: data }));
}

const maxLen = typeof P.max_len === 'number' && P.max_len > 0 ? P.max_len : 2000;

function cut(s) {
    s = String(s);
    return s.length > maxLen ? s.substring(0, maxLen) + '…(+' + (s.length - maxLen) + ')' : s;
}

// Wraps every overload of a method: `before` sees the receiver and the arguments, then the original runs untouched.
function observe(className, methodName, before) {
    let cls;
    try {
        cls = Java.use(className);
    } catch (e) {
        return false;
    }
    let method;
    try {
        method = cls[methodName];
    } catch (e) {
        return false;
    }
    if (!method || !method.overloads) return false;
    method.overloads.forEach(function (o) {
        o.implementation = function () {
            try {
                before(this, arguments);
            } catch (e) {
                emit('error', { hook: className + '.' + methodName, message: String(e) });
            }
            return o.apply(this, arguments);
        };
    });
    return true;
}

// The headers of a request into its record. Names alone and [name, value] pairs go under different keys: a list of
// two names would read like one [name, value] pair, and the masked copy of the log would lose the second name as a
// value.
function setHeaders(req, list) {
    req[P.values === true ? 'headers' : 'header_names'] = list;
}

// java.util.Map<String, List<String>> of request properties -> names, or [name, value] pairs with values
function headersOfMap(map) {
    const out = [];
    const it = map.entrySet().iterator();
    while (it.hasNext()) {
        const entry = Java.cast(it.next(), Java.use('java.util.Map$Entry'));
        const key = entry.getKey();
        if (key === null) continue;
        const name = key.toString();
        if (P.values === true) {
            const vals = Java.cast(entry.getValue(), Java.use('java.util.List'));
            for (let i = 0; i < vals.size(); i++) out.push([name, String(vals.get(i))]);
        } else if (out.indexOf(name) < 0) {
            out.push(name);
        }
    }
    return out;
}

function headersOfOkHttp(headers) {
    const out = [];
    const n = headers.size();
    for (let i = 0; i < n; i++) {
        const name = headers.name(i);
        if (P.values === true) out.push([name, headers.value(i)]);
        else if (out.indexOf(name) < 0) out.push(name);
    }
    return out;
}

function main() {
    if (typeof Java === 'undefined' || !Java.available) {
        emit('error', { message: 'no Java runtime in this process (not an Android app, or this frida has no Java bridge)' });
        return;
    }
    Java.perform(function () {
        const System = Java.use('java.lang.System');
        const seen = new Set();
        const hooks = {};

        // HttpURLConnection as Android implements it: log each connection once, when it first connects or reads.
        const huc = 'com.android.okhttp.internal.huc.HttpURLConnectionImpl';
        const onConnection = function (self) {
            const id = System.identityHashCode(self);
            if (seen.has(id)) return;
            if (seen.size > 10000) seen.clear();
            seen.add(id);
            const req = { via: 'HttpURLConnection', method: self.getRequestMethod(), url: cut(self.getURL().toString()) };
            try {
                setHeaders(req, headersOfMap(self.getRequestProperties()));
            } catch (e) {
                setHeaders(req, null);   // already connected: the properties are no longer readable
            }
            emit('http', req);
        };
        hooks.http_url_connection = ['connect', 'getInputStream', 'getOutputStream', 'getResponseCode']
            .map(function (m) { return observe(huc, m, onConnection); })
            .some(function (ok) { return ok; });

        // Without that implementation, at least the URLs the app opens
        if (!hooks.http_url_connection) {
            hooks.url_open_connection = observe('java.net.URL', 'openConnection', function (self) {
                emit('http', { via: 'URL.openConnection', url: cut(self.toString()) });
            });
        }

        // OkHttp 3 and 4 under their own names (an app that renames them with R8 is not covered)
        hooks.okhttp3 = observe('okhttp3.OkHttpClient', 'newCall', function (self, args) {
            const request = args[0];
            if (request === null || request === undefined) return;
            const req = { via: 'okhttp3', method: request.method(), url: cut(request.url().toString()) };
            setHeaders(req, headersOfOkHttp(request.headers()));
            emit('http', req);
        });

        emit('hooks', hooks);
    });
}

main();
