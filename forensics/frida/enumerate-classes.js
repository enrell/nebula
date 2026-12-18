// enumerate-classes: Lists the Java classes loaded in the app whose names match a pattern.
// Observation only: it reads the runtime's list of loaded classes; it loads, initializes and changes nothing.
// Output: one JSON object per line, {t, kind, data}: kind "class" per match, then "summary".
// @param pattern  regular expression on the class name, case-insensitive (default: every class)
// @param limit    most classes to list (default 5000); the summary still counts every match
'use strict';

const P = (typeof NEBULA_PARAMS === 'object' && NEBULA_PARAMS !== null) ? NEBULA_PARAMS : {};

function emit(kind, data) {
    console.log(JSON.stringify({ t: new Date().toISOString(), kind: kind, data: data }));
}

function main() {
    if (typeof Java === 'undefined' || !Java.available) {
        emit('error', { message: 'no Java runtime in this process (not an Android app, or this frida has no Java bridge)' });
        return;
    }
    let re;
    try {
        re = new RegExp(typeof P.pattern === 'string' && P.pattern !== '' ? P.pattern : '.', 'i');
    } catch (e) {
        emit('error', { message: 'pattern is not a regular expression: ' + e.message });
        return;
    }
    const limit = typeof P.limit === 'number' && P.limit > 0 ? P.limit : 5000;
    Java.perform(function () {
        let loaded = 0;
        let matched = 0;
        Java.enumerateLoadedClasses({
            onMatch: function (name) {
                loaded++;
                if (!re.test(name)) return;
                matched++;
                if (matched <= limit) emit('class', { name: name });
            },
            onComplete: function () {
                emit('summary', { loaded: loaded, matched: matched, listed: Math.min(matched, limit),
                                  truncated: Math.max(0, matched - limit), pattern: re.source });
            }
        });
    });
}

main();
