#include "fx.h"
#include "case.h"
#include "dashboard.h"
#include "paths.h"
#include "patterns.h"
#include "runner.h"
#include "team.h"
#include <QDate>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QDeadlineTimer>
#include <QLocale>
#include <QRegularExpression>
#include <cmath>
#include <cstdio>
#include <iostream>
#include <optional>

namespace Fx {

// --- helpers ----------------------------------------------------------------------------------------------------

QJsonObject schema(const QJsonObject &props, const QStringList &required) {
    QJsonObject o{{"type", "object"}, {"properties", props}};
    if (!required.isEmpty()) o["required"] = QJsonArray::fromStringList(required);
    return o;
}
QJsonObject str(const QString &d) { return {{"type", "string"}, {"description", d}}; }
QJsonObject num(const QString &d) { return {{"type", "number"}, {"description", d}}; }
QJsonObject boolean(const QString &d) { return {{"type", "boolean"}, {"description", d}}; }
// The command line also accepts a comma-separated string for these (strList splits it).
QJsonObject arr(const QString &d, const QString &itemType) { return {{"type", "array"}, {"description", d}, {"items", QJsonObject{{"type", itemType}}}}; }

namespace {

// A number as the text it was written as: 4711 and 20270115 (never 4711.0 or 2.02701e+07), 0.5. JSON numbers are
// doubles, so integers keep every digit up to 2^53; past that the shortest text that reads back the same.
QString numberText(double d) {
    if (std::isfinite(d) && d == std::floor(d) && std::fabs(d) < 9007199254740992.0) return QString::number(static_cast<qint64>(d));
    return QString::number(d, 'g', QLocale::FloatingPointShortest);
}

QString scalarText(const QJsonValue &v) {
    if (v.isDouble()) return numberText(v.toDouble());
    if (v.isBool()) return v.toBool() ? QStringLiteral("true") : QStringLiteral("false");
    return v.toString();
}

} // namespace

QString reqStr(const QJsonObject &p, const QString &key) {
    const QString s = scalarText(p[key]).trimmed();
    if (s.isEmpty()) throw Error("missing parameter: " + key);
    return s;
}

QStringList strList(const QJsonObject &p, const QString &key) {
    QStringList out;
    const QJsonValue v = p[key];
    if (v.isArray()) {
        for (const QJsonValue &x : v.toArray()) out << scalarText(x).trimmed();
    } else if (v.isString()) {
        for (const QString &s : v.toString().split(',', Qt::SkipEmptyParts)) out << s.trimmed();
    } else if (v.isDouble()) {
        out << numberText(v.toDouble());
    }
    out.removeAll(QString());
    return out;
}

QString absPath(const Ctx &ctx, const QString &p) {
    QString s = p.trimmed();
    if (s == "~") s = QDir::homePath();
    else if (s.startsWith("~/")) s = QDir::homePath() + s.mid(1);
    return QFileInfo(s).isRelative() ? QDir::cleanPath(QDir(ctx.cwd.isEmpty() ? QDir::currentPath() : ctx.cwd).absoluteFilePath(s)) : QDir::cleanPath(s);
}

namespace {
QString casesRoot() {
    const QString env = qEnvironmentVariable("NEBULA_CASES_DIR").trimmed();
    if (env.isEmpty()) return QDir::homePath() + "/cases";
    if (env == "~" || env.startsWith("~/")) return QDir::cleanPath(QDir::homePath() + env.mid(1));
    return QDir::cleanPath(QDir(env).absolutePath());
}
} // namespace

QString defaultCaseDir(const QString &title) {
    QString slug = title.trimmed().toLower();
    slug.replace(QRegularExpression("[^a-z0-9]+"), "-");
    slug = slug.left(60);
    while (slug.endsWith('-')) slug.chop(1);
    while (slug.startsWith('-')) slug.remove(0, 1);
    return casesRoot() + "/" + QDate::currentDate().toString("yyyy-MM-dd") + "-" + (slug.isEmpty() ? QStringLiteral("case") : slug);
}

// --- context ----------------------------------------------------------------------------------------------------

Case &Ctx::kase() {
    if (!m_case) {
        QString dir = caseDir.trimmed();
        if (dir.isEmpty()) dir = Case::locate(cwd);
        if (dir.isEmpty())
            throw Error("no case here: " + cwd + " is not inside a case. Create one with case.create, work from its directory, or pass case=DIR");
        m_case = Case::open(absPath(*this, dir));
    }
    return *m_case;
}

bool Ctx::hasCase() {
    if (m_case) return true;
    try {
        kase();
        return true;
    } catch (const Error &) {
        return false;
    }
}

QJsonValue Ctx::callApi(const QString &method, const QJsonObject &params) {
    if (!api) throw Error("this step needs the nebula window (it opens a pane), and nebula is not running");
    try {
        return api(method, params);
    } catch (const Error &) {
        throw;
    } catch (const std::exception &e) {
        throw Error(QString::fromUtf8(e.what()));
    }
}

Ctx Ctx::fromEnvironment(Api api) {
    Ctx c;
    c.cwd = QDir::currentPath();
    c.caseDir = qEnvironmentVariable("NEBULA_CASE").trimmed();
    bool ok = false;
    const int pane = qEnvironmentVariable("NEBULA_PANE").trimmed().toInt(&ok);
    c.callerPane = ok && pane >= 0 ? pane : -1;
    c.harness = qEnvironmentVariable("NEBULA_HARNESS").trimmed().toLower();
    c.session = qEnvironmentVariable("NEBULA_SESSION").trimmed();
    c.parentSession = qEnvironmentVariable("NEBULA_PARENT_SESSION").trimmed();
    c.agentId = qEnvironmentVariable("NEBULA_AGENT").trimmed();
    c.message = qEnvironmentVariable("NEBULA_MESSAGE").trimmed();
    c.toolCall = qEnvironmentVariable("NEBULA_TOOL_CALL").trimmed();
    c.harnessProcess = qEnvironmentVariable("NEBULA_HARNESS_PROCESS").trimmed();
    c.approval = qEnvironmentVariable("NEBULA_APPROVAL").trimmed();
    // An agent nebula started without a role is not the person at the window: "examiner" in custody means a person,
    // and the review gate must not take an agent's step for theirs (or theirs for the agent's). Neither is an agent
    // whose harness says who it is.
    c.actor = Case::normalizeActor(qEnvironmentVariable("NEBULA_ROLE"));
    if (c.actor.isEmpty() && c.callerPane >= 0) c.actor = QString("agent:pane-%1").arg(c.callerPane);
    if (c.actor.isEmpty() && !c.harness.isEmpty()) c.actor = Case::normalizeActor("agent:" + c.harness + (c.agentId.isEmpty() ? QString() : "/" + c.agentId));
    if (c.actor.isEmpty()) c.actor = QStringLiteral("examiner");
    c.api = std::move(api);
    return c;
}

QJsonObject Ctx::via() const {
    QJsonObject v;
    const auto put = [&](const char *key, const QString &value) {
        // ids, as the harness gave them: one line, short
        QString s = value.trimmed().left(200);
        s.remove(QRegularExpression("[\\x00-\\x1f\\x7f]"));
        if (!s.isEmpty()) v[key] = s;
    };
    put("harness", harness);
    put("session", session);
    put("parent_session", parentSession);
    put("agent", agentId);
    put("message", message);
    put("tool_call", toolCall);
    put("process", harnessProcess);
    return v;
}

// --- registry and dispatch --------------------------------------------------------------------------------------

const QList<Method> &allMethods() {
    static const QList<Method> all = [] {
        QList<Method> l;
        for (const auto &part : {caseMethods(), toolkitMethods(), webMethods(), apkMethods(), androidMethods(), instrumentMethods(),
                                 nativeMethods(), reportMethods(), teamMethods()})
            l += part;
        for (Method &m : l)
            if (m.needsCase) {
                QJsonObject props = m.schema["properties"].toObject();
                props["case"] = str("case directory (default: $NEBULA_CASE, else the case containing the current directory)");
                m.schema["properties"] = props;
            }
        return l;
    }();
    return all;
}

const Method *findMethod(const QString &name) {
    for (const Method &m : allMethods())
        if (m.name == name) return &m;
    return nullptr;
}

namespace {

QString shownValue(const QJsonValue &v) {
    const QString s = v.isString() ? "'" + v.toString() + "'" : QString::fromUtf8(QJsonDocument(QJsonArray{v}).toJson(QJsonDocument::Compact)).mid(1).chopped(1);
    return s.size() > 80 ? s.left(80) + "…" : s;
}

// Each value as the type the method's schema declares. MCP clients send numbers where a schema says text (a ticket
// number, a device serial: 4711 must not become "" or 4711.0) and text where it says number or boolean ("10",
// "true"); a null is a value not given.
QJsonObject typedParams(const QString &method, const QJsonObject &in, const QJsonObject &schema) {
    const QJsonObject props = schema["properties"].toObject();
    QJsonObject out = in;
    for (auto it = in.begin(); it != in.end(); ++it) {
        if (!props.contains(it.key())) continue;
        const QJsonObject prop = props[it.key()].toObject();
        const QString type = prop["type"].toString();
        const QJsonValue v = it.value();
        const auto wrong = [&](const QString &want) { return Error(method + ": " + it.key() + " is " + want + ", not " + shownValue(v)); };
        if (v.isNull() || v.isUndefined()) {
            out.remove(it.key());
        } else if (type == "string") {
            if (v.isDouble() || v.isBool()) out[it.key()] = scalarText(v);
        } else if (type == "number" || type == "integer") {
            if (v.isString()) {
                const QString s = v.toString().trimmed();
                bool ok = false;
                const double d = s.toDouble(&ok);
                if (s.isEmpty()) out.remove(it.key());
                else if (!ok || !std::isfinite(d)) throw wrong("a number");
                else out[it.key()] = d;
            } else if (!v.isDouble()) {
                throw wrong("a number");
            }
        } else if (type == "boolean") {
            if (v.isString()) {
                const QString s = v.toString().trimmed().toLower();
                if (s.isEmpty()) out.remove(it.key());
                else if (s == "true" || s == "1" || s == "yes" || s == "on") out[it.key()] = true;
                else if (s == "false" || s == "0" || s == "no" || s == "off") out[it.key()] = false;
                else throw wrong("true or false");
            } else if (v.isDouble()) {
                out[it.key()] = v.toDouble() != 0;
            } else if (!v.isBool()) {
                throw wrong("true or false");
            }
        } else if (type == "array" && prop["items"].toObject()["type"].toString("string") == "string") {
            if (v.isDouble() || v.isBool()) {
                out[it.key()] = scalarText(v);
            } else if (v.isArray()) {
                QJsonArray a;
                for (const QJsonValue &x : v.toArray()) a << ((x.isDouble() || x.isBool()) ? QJsonValue(scalarText(x)) : x);
                out[it.key()] = a;
            }
        }
    }
    return out;
}

QJsonValue cut(const QJsonValue &v) {
    if (v.isString()) {
        const QString s = v.toString();
        return s.size() > 600 ? QJsonValue(s.left(600) + "…") : v;
    }
    if (v.isArray()) {
        QJsonArray a;
        for (const QJsonValue &x : v.toArray()) a << cut(x);
        return a;
    }
    if (v.isObject()) {
        const QJsonObject o = v.toObject();
        QJsonObject r;
        for (auto it = o.begin(); it != o.end(); ++it) r[it.key()] = cut(it.value());
        return r;
    }
    return v;
}

// What of a call's parameters goes into the custody log: credentials masked at any depth (header values, cookies,
// URL user info and query values, keys, anything that looks like a secret), long text cut. The log is append-only
// and hash-chained: what lands in it cannot be taken out again.
QJsonObject recordedParams(const QJsonObject &p) { return cut(Patterns::redactJson(p)).toObject(); }

// what of a result goes into the custody log: ids, paths and small scalars, never bulk output
QJsonObject brief(const QJsonValue &v) {
    QJsonObject out;
    if (!v.isObject()) return out;
    const QJsonObject o = v.toObject();
    for (auto it = o.begin(); it != o.end(); ++it) {
        const QJsonValue x = it.value();
        if (x.isBool() || x.isDouble() || (x.isString() && x.toString().size() <= 200)) out[it.key()] = x;
        else if (x.isArray() && x.toArray().size() <= 20) {
            bool flat = true;
            for (const QJsonValue &e : x.toArray()) flat &= e.isString() || e.isDouble();
            if (flat) out[it.key()] = x;
        }
    }
    return Patterns::redactJson(out).toObject();
}
// What a closed case still takes: its reopening (case.update status=open, with a reason; who may is case.update's
// rule), a check, the report and what a harness saw happen. Their entries, and those of every refused step, go to the
// post-closure journal, not the custody log (Case::kAfterCloseFile). Nothing runs once a case is closed: closing is
// refused while a derived artifact is open (a capture or session still running is one), so there is nothing to stop.
// Everything else that writes is refused.
bool allowedOnClosed(const QString &name, const QJsonObject &params) {
    if (name == "case.verify" || name == "report.build" || name == "activity.record") return true;
    if (name != "case.update") return false;
    for (auto it = params.begin(); it != params.end(); ++it)
        if (it.key() != "status" && it.key() != "reason" && it.key() != "case") return false;
    return params["status"].toString().trimmed().toLower() == "open";
}

// What a check records: its verdict and each problem it found (the first 50, credentials masked), so a failed check
// stays on record after its cause is put right, and the report can list it
void verifyDetails(const QJsonObject &r, QJsonObject &d) {
    QJsonObject res{{"ok", r["ok"]}, {"hashed_files", r["hashed_files"]}, {"checked", r["checked"]}};
    const QJsonObject chain = r["chain"].toObject();
    for (const char *k : {"head", "entries", "expected_head_found"})
        if (chain.contains(k)) res[k] = chain[k];
    if (r.contains("custody_error")) res["custody_error"] = r["custody_error"];
    d["result"] = res;
    const QJsonArray all = r["problems"].toArray();
    QJsonArray first;
    for (qsizetype i = 0; i < all.size() && i < 50; ++i) first << Patterns::redactText(all[i].toString()).left(500);
    d["problems"] = first;
    d["problems_total"] = all.size();
    if (!r["unfinished"].toArray().isEmpty()) d["unfinished"] = r["unfinished"].toArray().size();
    // the kit as the check found it: which files drifted from what kit.installed wrote (not a problem of the record)
    QJsonArray drift;
    for (const QJsonValue &v : r["kit_drift"].toArray()) {
        const QJsonObject k = v.toObject();
        if (drift.size() < 50)
            drift << QJsonObject{{"file", Patterns::redactText(k["file"].toString()).left(300)}, {"problem", k["problem"]}, {"security", k["security"]}};
    }
    if (!drift.isEmpty()) {
        d["kit_drift"] = drift;
        d["kit_drift_total"] = r["kit_drift"].toArray().size();
    }
}

// The methods that examine evidence (and what devices and captures hold): what they mask, they found in evidence. The
// rest mask what their caller gave them (parameters, notes, request headers) or what the record already holds.
// web.acquire is not one: what it masks is the caller's request and what the server answered it.
bool examinesEvidence(const QString &name) {
    static const QStringList methods{"android.logcat", "android.pull", "android.pull_apk", "android.shell", "proxy.stop"};
    return name.startsWith("apk.") || name.startsWith("native.") || name.startsWith("frida.") ||
           (name.startsWith("web.") && name != "web.acquire") || methods.contains(name);
}

// Every text of a call's parameters, one per line: what the caller gave it
QString paramText(const QJsonValue &v) {
    if (v.isString()) return v.toString();
    QStringList parts;
    if (v.isArray())
        for (const QJsonValue &x : v.toArray()) parts << paramText(x);
    if (v.isObject())
        for (const QJsonValue &x : v.toObject()) parts << paramText(x);
    return parts.join('\n');
}

// The credentials found in evidence (see Patterns::Register) that any text of a call's parameters names, masked
QStringList foundCredentialsIn(const QJsonValue &v) {
    if (v.isString()) return Patterns::foundCredentials(v.toString());
    QStringList out;
    const auto add = [&](const QJsonValue &x) {
        for (const QString &m : foundCredentialsIn(x))
            if (!out.contains(m)) out << m;
    };
    if (v.isArray())
        for (const QJsonValue &x : v.toArray()) add(x);
    if (v.isObject())
        for (const QJsonValue &x : v.toObject()) add(x);
    return out;
}

// The lead and the person at the window: the scope, the case record, adopting a changed state file, repairing the
// log and overriding the board are theirs
bool leadOrExaminer(const QString &actor) {
    const QString a = Case::normalizeActor(actor);
    return a == "lead" || a == "examiner";
}

} // namespace

QJsonValue call(const QString &name, const QJsonObject &given, Ctx &ctx) {
    const Method *m = findMethod(name);
    if (!m) throw Error("unknown method: " + name + " (`nebula fx --help` lists them)");
    const QJsonObject params = typedParams(name, given, m->schema);
    ctx.actor = Case::normalizeActor(ctx.actor);
    if (ctx.actor.isEmpty()) ctx.actor = "examiner";
    for (const QJsonValue &r : m->schema["required"].toArray()) {
        const QJsonValue v = params[r.toString()];
        if (v.isUndefined() || v.isNull() || (v.isString() && v.toString().trimmed().isEmpty()) || (v.isArray() && v.toArray().isEmpty()))
            throw Error(name + ": missing parameter " + r.toString());
    }
    // An empty case= is a value not given (clients fill optional fields with ""): $NEBULA_CASE or the working
    // directory still decides, instead of the working directory alone.
    const QString caseParam = params["case"].toString().trimmed();
    if (!caseParam.isEmpty()) {
        ctx.caseDir = absPath(ctx, caseParam);
        ctx.setCase(nullptr);
    }
    if (m->needsCase) ctx.kase();
    // Fingerprints of the secrets this call masks (in its results, its custody entry, the files it writes) use the
    // case's own key: they agree across the calls of one case and cannot be tested against guesses outside it. And the
    // case's register of masked values: what this call masks is masked in the case's later records too, wherever it
    // appears, and what earlier calls masked is masked here. A case that cannot hold the key (read-only media) falls
    // back to this process's random key, without a register.
    std::optional<Case::Redaction> redaction;
    const bool withCase = m->needsCase || ctx.hasCase();
    if (withCase) {
        // entries the store makes for this call without being told who (an artifact a tool adapter opens) name the caller
        ctx.kase().setCaller(ctx.actor);
        redaction.emplace(ctx.kase());
    }

    const bool record = m->kind != Method::Read && name != "case.create";
    const QJsonObject via = ctx.via();
    QString approval = ctx.approval.trimmed().left(200);
    approval.remove(QRegularExpression("[\\x00-\\x1f\\x7f]"));
    const auto details = [&](const QString &outcome) {
        QJsonObject d{{"params", recordedParams(params)}, {"outcome", outcome}};
        if (ctx.callerPane >= 0) d["pane"] = ctx.callerPane;
        if (!via.isEmpty()) d["via"] = via;
        if (!approval.isEmpty()) d["approval"] = approval;
        return d;
    };
    // Records an entry; a log that cannot take it is reported with the step's own outcome rather than in its place.
    // Returns why it could not be written, or "".
    const auto note = [&](const QJsonObject &d, QJsonObject *entry = nullptr) -> QString {
        try {
            const QJsonObject e = ctx.kase().log(ctx.actor, name, d);
            if (entry) *entry = e;
        } catch (const std::exception &e) {
            return QString::fromUtf8(e.what());
        }
        if (d["outcome"].toString() != "started") refreshDashboard(ctx.kase());
        return {};
    };
    // A step the case's rules stop before it runs: recorded as refused, and the caller told so
    const auto refuse = [&](const QString &msg) {
        QJsonObject d = details("refused");
        d["error"] = Patterns::redactText(msg).left(1000);
        const QString unrecorded = note(d);
        throw Refused(unrecorded.isEmpty() ? msg : msg + " The refusal could not be recorded: " + unrecorded);
    };

    // a closed case is the record as it was handed over: nothing more goes into it until the lead reopens it
    const bool closed = record && withCase && ctx.kase().info()["status"].toString() == "closed";
    if (closed && !allowedOnClosed(name, params))
        refuse("refused: the case is closed, and a closed case takes no more steps (" + name +
               " would change it). If the work must go on, ask the lead: reopening a case is theirs, with a reason. The refusal is in the "
               "case's post-closure journal (case.custody after_close=true)");
    // a step that began while the case was open ends in the custody log, even when the case is closed meanwhile
    std::optional<Case::RecordAfterClose> began;
    if (record && withCase && !closed) began.emplace(ctx.kase());

    if (m->kind == Method::Active) {
        const QString problem = ctx.kase().authorizationProblem();
        // an attempt to reach a target without a current authorization is part of the record too
        if (!problem.isEmpty())
            refuse("refused: " + problem + ". " + name + " reaches a target outside the case, which needs a recorded authorization in "
                   "force: ask the lead to check the authorization");
        // a credential found in evidence is a finding, never a key: no active step carries one (a token in a URL, in a
        // command run on a device, in a script), unless the scope's rules say the team may use them
        const QStringList found = foundCredentialsIn(params);
        if (!found.isEmpty() && !ctx.kase().allowsFoundCredentials())
            refuse("refused: a parameter of " + name + " carries a credential found in evidence (" + found.join(", ") +
                   "). A credential found in evidence is a finding, not a key: record it (finding_add, with where it was found and what it "
                   "would open) and do not use it. Using one is allowed only when the scope's rules say so, with a rule that starts \"" +
                   Case::kFoundCredentialsRule + "\", which the examiner sets. Nothing was run");
    }

    // An active step is on record before it reaches anything: killed on the way (a timeout, a closed window), it
    // still leaves its "started" entry, which case.verify and the report list as unfinished
    int startedSeq = -1;
    if (m->kind == Method::Active) {
        QJsonObject entry;
        const QString unrecorded = note(details("started"), &entry);
        if (!unrecorded.isEmpty())
            throw Error(name + " did not run: its start could not be recorded in custody (" + unrecorded + "), and an active step runs only "
                        "once it is on record");
        startedSeq = entry["seq"].toInt();
    }
    const auto outcome = [&](const QString &what) {
        QJsonObject d = details(what);
        if (startedSeq >= 0) d["started_seq"] = startedSeq;
        return d;
    };

    QJsonValue result;
    // what the store masked in text the caller wrote (Case's written fields): the caller is told, so it learns the form
    Patterns::WrittenMasks written;
    try {
        // what an examination masks was found in evidence: the register marks it so (web.acquire does not send it)
        std::optional<Patterns::Examining> examining;
        if (examinesEvidence(name)) examining.emplace(paramText(params));
        result = m->run(params, ctx);
    } catch (const std::exception &e) {
        const QString msg = QString::fromUtf8(e.what());
        // a module's own scope check (requireHost, requirePackage, requireDevice) stops the step before it starts; the
        // caller is told it was refused, not that it failed, as the custody log is
        const bool refused = dynamic_cast<const Refused *>(&e);
        QString unrecorded;
        if (record && ctx.hasCase()) {
            QJsonObject d = outcome(refused ? "refused" : "error");
            d["error"] = Patterns::redactText(msg).left(1000);
            unrecorded = note(d);
        }
        const QString text = unrecorded.isEmpty() ? msg : msg + " (the " + (refused ? "refusal" : "failure") + " could not be recorded in custody: " + unrecorded + ")";
        if (refused) throw Refused(text);
        throw Error(text);
    }
    if (!written.masks().isEmpty() && result.isObject()) {
        QJsonObject r = result.toObject();
        r["masked"] = QJsonArray::fromStringList(written.fingerprints());
        r["masked_note"] = "nebula masked " + QString::number(written.masks().size()) + " value(s) in what you wrote before storing it (" +
                           written.masks().join(", ") + "): a credential found in evidence or one in a known key or token format. Name a "
                           "credential the way nebula prints it (" + written.masks().first() + ") or as \"the value with fingerprint " +
                           written.fingerprints().value(0) + "\", never by its value";
        result = r;
    }
    if (record && ctx.hasCase()) {
        QJsonObject d = outcome("ok");
        if (name == "case.verify" && result.isObject()) verifyDetails(result.toObject(), d);
        else d["result"] = brief(result);
        const QString unrecorded = note(d);
        if (!unrecorded.isEmpty()) {
            // a check is what shows the examiner that the log is damaged: its answer must not be lost with the entry
            if (name == "case.verify" && result.isObject()) {
                QJsonObject r = result.toObject();
                r["ok"] = false;
                r["custody_error"] = "this check could not be recorded: " + unrecorded;
                return r;
            }
            throw Error(name + " ran, but its custody entry could not be written: " + unrecorded);
        }
    }
    return result;
}

// --- case methods -----------------------------------------------------------------------------------------------

namespace {

// What one list answer holds at most, as compact JSON: well under what an agent harness keeps of a tool result before
// it cuts it (opencode saves longer ones to a file of its own, outside the case)
constexpr qsizetype kListBudget = 40000;

QString clipped(const QString &s, int n) { return s.size() > n ? s.left(n - 1) + "…" : s; }

// A finding as finding.list shows it by default: enough to choose which to read in full
QJsonObject findingSummary(const QJsonObject &f) {
    const QJsonArray reviews = f["reviews"].toArray();
    QJsonObject o{{"id", f["id"]}, {"title", clipped(f["title"].toString(), 160)}, {"severity", f["severity"]}, {"status", f["status"]},
                  {"verdict", reviews.isEmpty() ? QString() : reviews.last().toObject()["verdict"].toString()}, {"evidence", f["evidence"]}};
    if (f["review_stale"].toBool()) o["review_stale"] = true;
    return o;
}

// A custody entry as case.custody compact=true shows it
QJsonObject compactEntry(const QJsonObject &e) {
    const QJsonObject d = e["details"].toObject();
    QJsonObject o{{"seq", e["seq"]}, {"time", e["time"]}, {"actor", e["actor"]}, {"action", e["action"]}};
    if (d.contains("outcome")) o["outcome"] = d["outcome"];
    if (d["id"].isString()) o["id"] = d["id"];
    if (d["params"].isObject() && !d["params"].toObject().isEmpty())
        o["params"] = clipped(QString::fromUtf8(QJsonDocument(d["params"].toObject()).toJson(QJsonDocument::Compact)), 200);
    if (d["error"].isString()) o["error"] = clipped(d["error"].toString(), 200);
    return o;
}

// fields=seq,action,details.outcome: those keys of an entry (seq always)
QJsonObject entryFields(const QJsonObject &e, const QStringList &fields) {
    QJsonObject o{{"seq", e["seq"]}};
    for (const QString &f : fields) {
        if (f.startsWith("details.")) {
            const QString k = f.mid(8);
            const QJsonObject d = e["details"].toObject();
            if (d.contains(k)) {
                QJsonObject det = o["details"].toObject();
                det[k] = d[k];
                o["details"] = det;
            }
        } else if (e.contains(f)) {
            o[f] = e[f];
        }
    }
    return o;
}

// One page of a log (the custody log or the post-closure journal), newest last, as case.custody gives it
QJsonObject custodyPage(const QJsonArray &all, const QJsonObject &p, const QString &file) {
    constexpr int kMax = 100;
    const QString action = p["action"].toString().trimmed(), actor = p["actor"].toString().trimmed(), session = p["session"].toString().trimmed();
    const QStringList fields = strList(p, "fields");
    const bool compactForm = p["compact"].toBool();
    for (const QString &f : fields)
        if (!QStringList{"seq", "time", "actor", "action", "details", "prev", "hash", "closed_seq"}.contains(f) && !f.startsWith("details."))
            throw Error("fields are entry keys (seq, time, actor, action, details, prev, hash) or details.<key>, not " + f);
    const int asked = p.contains("last") ? p["last"].toInt() : 50;
    if (asked < 0) throw Error("last is 1 to 100 (the newest entries; page back with before=)");
    const int last = asked == 0 || asked > kMax ? kMax : asked;
    const qint64 before = p.contains("before") ? qint64(p["before"].toDouble()) : -1;
    // the entries that match, in log order
    QList<QJsonObject> match;
    for (const QJsonValue &v : all) {
        const QJsonObject e = v.toObject();
        if (!action.isEmpty() && !(e["action"].toString() == action || (action.endsWith('.') && e["action"].toString().startsWith(action)) ||
                                   (action.endsWith('*') && e["action"].toString().startsWith(action.chopped(1)))))
            continue;
        if (!actor.isEmpty() && e["actor"].toString() != actor) continue;
        if (!session.isEmpty() && e["details"].toObject()["via"].toObject()["session"].toString() != session) continue;
        if (before >= 0 && e["seq"].toInteger() >= before) continue;
        match << e;
    }
    QJsonArray entries;
    qsizetype bytes = 0;
    qsizetype first = match.size();
    for (qsizetype i = match.size() - 1; i >= 0 && entries.size() < last; --i) {
        const QJsonObject e = compactForm ? compactEntry(match[i]) : fields.isEmpty() ? match[i] : entryFields(match[i], fields);
        const qsizetype n = QJsonDocument(e).toJson(QJsonDocument::Compact).size();
        if (!entries.isEmpty() && bytes + n > kListBudget) break;
        bytes += n;
        entries.prepend(e);
        first = i;
    }
    QJsonObject out{{"file", file}, {"entries", entries}, {"shown", entries.size()}, {"matching", match.size()}, {"total", all.size()},
                    {"truncated", first > 0}};
    if (!all.isEmpty()) {
        const QJsonObject h = all.last().toObject();
        out["head"] = QJsonObject{{"seq", h["seq"]}, {"hash", h["hash"]}};
    }
    if (first > 0) {
        QStringList next{"case.custody", "before=" + QString::number(match[first]["seq"].toInteger()), "last=" + QString::number(last)};
        for (const char *k : {"action", "actor", "session", "fields"})
            if (p.contains(k)) next << QString(k) + "=" + (QString(k) == "fields" ? fields.join(',') : p[k].toString());
        if (compactForm) next << "compact=true";
        if (file != "custody.log") next << "after_close=true";
        out["next"] = next.join(' ');
        out["note"] = QString("%1 older matching entr%2 not shown (at most %3 entries or about %4 KB per answer): %5")
                          .arg(first)
                          .arg(first == 1 ? "y is" : "ies are")
                          .arg(kMax)
                          .arg(kListBudget / 1000)
                          .arg(out["next"].toString());
    }
    if (asked == 0 || asked > kMax) out["last_note"] = QString("last is at most %1: older entries come page by page (before=)").arg(kMax);
    return out;
}

QJsonObject compactEvidence(const QJsonObject &e) {
    return {{"id", e["id"]}, {"name", e["name"]}, {"size", e["size"]}, {"sha256", e["sha256"]}, {"source", e["source"]},
            {"method", e["method"]}, {"acquired", e["acquired"]}, {"description", e["description"]}};
}

QJsonObject scopeFromParams(const QJsonObject &p) {
    const QString granted = p["granted"].toString().trimmed();
    return {{"authorization", QJsonObject{{"authorized_by", p["authorized_by"].toString()}, {"reference", p["reference"].toString()},
                                          {"granted", granted.isEmpty() ? QDate::currentDate().toString(Qt::ISODate) : granted},
                                          {"expires", p["expires"].toString()}, {"statement", p["statement"].toString()}}},
            {"targets", QJsonObject{{"hosts", QJsonArray::fromStringList(strList(p, "hosts"))},
                                    {"packages", QJsonArray::fromStringList(strList(p, "packages"))},
                                    {"devices", QJsonArray::fromStringList(strList(p, "devices"))},
                                    {"lab_devices", p.contains("lab_devices") ? p["lab_devices"].toBool() : true}}},
            // free text: a string is one rule, whatever commas it holds (Case::setScope reads it)
            {"rules", p["rules"]}, {"broad", p["broad"].toBool(false)}};
}

const QJsonObject kAuthProps{
    {"authorized_by", str("who authorized the work (name and role, or organization)")},
    {"reference", str("the authorization's reference: contract, ticket, engagement letter or written permission")},
    {"granted", str("when it starts: YYYY-MM-DD (the whole day) or a date and time with its offset (2026-12-17T09:00:00-03:00); default today")},
    {"expires", str("when it ends: YYYY-MM-DD (the whole day) or a date and time with its offset; empty for none")},
    {"statement", str("what the authorization allows, in its own words")},
};

QJsonObject withAuth(QJsonObject props) {
    for (auto it = kAuthProps.begin(); it != kAuthProps.end(); ++it) props[it.key()] = it.value();
    return props;
}

} // namespace

QList<Method> caseMethods() {
    QList<Method> m;

    m << Method{"case.create",
                "Opens a new investigation: a case directory with its authorization and scope, an empty custody log, evidence and derived "
                "folders, and the team kit (AGENTS.md, role briefs, playbooks, MCP config) so agents started there know the method. "
                "Record the authorization now: active steps (network, devices, apps) are refused without it. Opens a nebula space for "
                "the case when nebula is running (open=false to skip). dir defaults to ~/cases/<date>-<title> ($NEBULA_CASES_DIR for ~/cases).",
                schema(withAuth({{"title", str("short case title")}, {"dir", str("case directory (new or empty)")}, {"examiner", str("lead examiner")},
                                 {"purpose", str("the question the investigation answers")},
                                 {"methodology", arr("web, mobile, native, network")},
                                 {"hosts", arr("authorized hosts: example.com, *.example.com, 10.0.0.0/24")},
                                 {"packages", arr("authorized Android packages: com.example.app or com.example.*")},
                                 {"devices", arr("examiner-controlled device serials (emulators are allowed by default)")},
                                 {"rules", arr("rules of engagement, each one whole: a text is one rule (one per line for several), never split at "
                                               "its commas, e.g. 'Monday to Friday, 09:00-18:00 BRT'")},
                                 {"broad", boolean("the hosts hold a pattern that covers far more than an engagement names (*, 0.0.0.0/0, ::/0, "
                                                   "*.com) on purpose; recorded as broad")},
                                 {"open", boolean("open a nebula space for the case, default true")}}),
                       {"title"}),
                Method::Write, false,
                [](const QJsonObject &p, Ctx &ctx) -> QJsonValue {
                    QString dir = p["dir"].toString().trimmed();
                    if (dir.isEmpty()) dir = defaultCaseDir(p["title"].toString());
                    dir = absPath(ctx, dir);
                    QJsonObject info{{"title", p["title"]}, {"examiner", p["examiner"].toString(ctx.actor)}, {"purpose", p["purpose"]},
                                     {"methodology", QJsonArray::fromStringList(strList(p, "methodology"))}};
                    auto c = Case::create(dir, info, scopeFromParams(p), ctx.actor);
                    ctx.setCase(c);
                    ctx.caseDir = c->dir();
                    const QStringList kitWarnings = installCaseKit(*c, ctx.actor);
                    QJsonObject out{{"case", c->id()}, {"dir", c->dir()}, {"authorization_problem", c->authorizationProblem()}};
                    // instruction files above the case, a foreign opencode.json: the examiner sees them now, not only in custody
                    if (!kitWarnings.isEmpty()) out["warnings"] = QJsonArray::fromStringList(kitWarnings);
                    if (p["open"].toBool(true) && ctx.api) {
                        try {
                            out["space"] = ctx.callApi("space.create", {{"cwd", c->dir()}, {"name", c->info()["title"].toString()}}).toObject()["space"];
                        } catch (const Error &) {
                            // nebula is not running: the case exists all the same
                        }
                    }
                    return out;
                }};

    m << Method{"case.info", "The case: info, authorization and scope, counts (evidence, derived, findings by status and severity, tasks), the custody head and whether the authorization is valid.",
                schema({}), Method::Read, true,
                [](const QJsonObject &, Ctx &ctx) -> QJsonValue {
                    Case &c = ctx.kase();
                    return QJsonObject{{"dir", c.dir()}, {"info", c.info()}, {"scope", c.scope()}, {"summary", c.summary()}};
                }};

    m << Method{"case.list", "Cases under the cases folder ($NEBULA_CASES_DIR, default ~/cases) or root=DIR: id, title, status, created, dir.",
                schema({{"root", str("folder to look in")}}), Method::Read, false,
                [](const QJsonObject &p, Ctx &ctx) -> QJsonValue {
                    const QString root = !p["root"].toString().trimmed().isEmpty() ? absPath(ctx, p["root"].toString()) : casesRoot();
                    QJsonArray out;
                    for (const QString &d : QDir(root).entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name)) {
                        const QString dir = root + "/" + d;
                        if (!QFileInfo(dir + "/case.json").isFile()) continue;
                        try {
                            const QJsonObject i = Case::open(dir)->info();
                            out << QJsonObject{{"id", i["id"]}, {"title", i["title"]}, {"status", i["status"]}, {"created", i["created"]}, {"dir", dir}};
                        } catch (const Error &) {
                        }
                    }
                    return QJsonObject{{"root", root}, {"cases", out}};
                }};

    m << Method{"case.open", "Opens a case in nebula as a space of its own (its directory, its title), so agents and tools started there work on it.",
                schema({{"dir", str("case directory")}}, {"dir"}), Method::Read, false,
                [](const QJsonObject &p, Ctx &ctx) -> QJsonValue {
                    auto c = Case::open(absPath(ctx, p["dir"].toString()));
                    return ctx.callApi("space.create", {{"cwd", c->dir()}, {"name", c->info()["title"].toString()}});
                }};

    m << Method{"case.dashboard",
                "Shows the case at a glance next to the panes: authorization, counts, findings and their review state, the team board, "
                "evidence, recent custody entries, and the integrity of the case (custody chain, state files, stale reviews). It redraws "
                "itself after every recorded step. Returns its file; without a nebula window it only writes the file.",
                schema({{"where", str("right | down | tab | modal (default right)")}, {"open", boolean("show it in nebula, default true")}}),
                Method::Read, true,
                [](const QJsonObject &p, Ctx &ctx) -> QJsonValue {
                    Case &c = ctx.kase();
                    writeDashboard(c);
                    QJsonObject out{{"file", dashboardPath(c)}};
                    if (p["open"].toBool(true)) {
                        const QString where = p["where"].toString().trimmed();
                        try {
                            const QJsonObject r = ctx.callApi("view.show", {{"file", dashboardPath(c)}, {"cwd", c.dir()}, {"title", "Case " + c.id()},
                                                                             {"where", where.isEmpty() ? QStringLiteral("right") : where}}).toObject();
                            out["view"] = r["view"];
                        } catch (const Error &e) {
                            // headless (a server, CI): the file is the dashboard, and it stays current
                            out["note"] = "not shown: " + e.message() + ". Open the file in nebula (view.show file=...), or pass open=false.";
                        }
                    }
                    return out;
                }};

    m << Method{"case.update",
                "Changes the case record: title, purpose, examiner, methodology, status (open|closed), conclusion. The lead's (or the "
                "examiner's) alone. Closing is refused while a derived artifact is open (a capture or session still running: stop it, or "
                "seal or fail the artifact first). The custody log of a closed case ends at its closing entry, the head to quote. A closed "
                "case refuses every step that would change it except this reopening (status=open with a reason=); case.verify, "
                "report.build and activity.record still run, and they and every refusal are recorded in its post-closure journal "
                "(case.custody after_close=true), which case.info, the dashboard and the report show and which reopening seals into the "
                "custody log.",
                schema({{"title", str("")}, {"purpose", str("")}, {"examiner", str("")}, {"methodology", arr("")}, {"status", str("open | closed")},
                        {"conclusion", str("final conclusion")}, {"reason", str("why: required to reopen a closed case, recorded with the change")}}),
                Method::Write, true,
                [](const QJsonObject &p, Ctx &ctx) -> QJsonValue {
                    if (!leadOrExaminer(ctx.actor))
                        throw Refused("refused: the case record (its question, status and conclusion) is the lead's to change, and this call is from " +
                                      ctx.actor + ": ask the lead");
                    Case &c = ctx.kase();
                    const QString reason = p["reason"].toString().trimmed();
                    if (c.info()["status"].toString() == "closed" && p["status"].toString().trimmed() == "open" && reason.isEmpty())
                        throw Error("a closed case is reopened with a reason (reason=...): it is recorded with the change");
                    QJsonObject patch = p;
                    patch.remove("case");
                    patch.remove("reason");
                    if (patch.contains("status")) patch["status"] = patch["status"].toString().trimmed().toLower();
                    if (patch.contains("methodology")) patch["methodology"] = QJsonArray::fromStringList(strList(p, "methodology"));
                    c.updateInfo(patch, ctx.actor, reason);
                    return c.info();
                }};

    m << Method{"case.scope",
                "Changes the authorization and the targets it covers. add_/remove_ hosts, packages and devices (hosts, packages, devices "
                "replace a list); any authorization field replaces the recorded one. Only the lead and the examiner change the scope, "
                "and the authorization fields (authorized_by, reference, granted, expires, statement) only the examiner, or the lead "
                "with the examiner's approval through the harness: every change is in the custody log. A pattern that covers far more "
                "than an engagement names (0.0.0.0/0, ::/0, *.com, *.co.uk; a bare * is never a host) needs broad=true. The change starts from the scope the custody log "
                "recorded; a scope.json edited outside nebula is refused until it is adopted (case.adopt_state).",
                schema(withAuth({{"add_hosts", arr("hosts to add: example.com, *.example.com, 10.0.0.0/24")}, {"remove_hosts", arr("hosts to remove")},
                                 {"hosts", arr("replace the hosts")},
                                 {"add_packages", arr("packages to add")}, {"remove_packages", arr("packages to remove")},
                                 {"packages", arr("replace the packages")},
                                 {"add_devices", arr("device serials to add")}, {"remove_devices", arr("device serials to remove")},
                                 {"devices", arr("replace the device serials")},
                                 {"lab_devices", boolean("treat local emulators (emulator-<port>) as in scope (default true)")},
                                 {"rules", arr("replace the rules of engagement (a text is one rule, never split at its commas; one per line for several)")},
                                 {"add_rules", arr("rules of engagement to add (a text is one rule, never split at its commas)")},
                                 {"broad", boolean("a broad host pattern (0.0.0.0/0, ::/0, *.com, *.co.uk; a bare * is never a host) is meant: recorded as broad")}})),
                Method::Write, true,
                [](const QJsonObject &p, Ctx &ctx) -> QJsonValue {
                    Case &c = ctx.kase();
                    // read, changed and written under the case lock: two changes at once both land, and a host one of
                    // them removed is never put back by the other. Who may change what is the store's rule.
                    QJsonObject patch = p;
                    patch.remove("case");
                    c.patchScope(patch, ctx.actor, !ctx.approval.trimmed().isEmpty());
                    return QJsonObject{{"scope", c.scope()}, {"authorization_problem", c.authorizationProblem()}};
                }};

    m << Method{"case.verify",
                "Checks the integrity of the case: re-hashes every original against its recorded SHA-256, re-checks every sealed derived "
                "artifact against its manifest, walks the custody chain and checks the case's state files and reviews against it. The check "
                "itself is recorded, with every problem it found (problems: one line each). hash=false checks the chain and the files' "
                "presence (a file added to a sealed artifact too) without re-hashing. head= is a custody head kept outside the case (from "
                "an earlier report): a log cut back or rewritten since does not contain it. unfinished lists active steps that started and "
                "never recorded how they ended. On the command line it exits with 4 when the case does not verify.",
                schema({{"hash", boolean("re-hash files, default true")}, {"head", str("a custody head recorded earlier, kept outside the case")}}),
                Method::Write, true,
                [](const QJsonObject &p, Ctx &ctx) -> QJsonValue { return ctx.kase().verify(p["hash"].toBool(true), p["head"].toString().trimmed()); }};

    m << Method{"case.repair",
                "Repairs a custody log whose last write was interrupted (appends refuse it until then): moves the damaged bytes into "
                ".nebula/custody-damaged-*.bin, cuts the log back to its last whole entry and records that. Never touches whole entries. "
                "The lead's or the examiner's.",
                schema({}), Method::Write, true,
                [](const QJsonObject &, Ctx &ctx) -> QJsonValue {
                    if (!leadOrExaminer(ctx.actor)) throw Refused("refused: repairing the custody log is the lead's (or the examiner's), and this call is from " + ctx.actor + ": tell the lead");
                    return ctx.kase().repairCustody(ctx.actor);
                }};

    m << Method{"case.adopt_state",
                "Takes a state file (case.json, scope.json, findings.json, tasks.json, timeline.json) that changed outside nebula back into "
                "the record, after the lead or the examiner looked at the change: nebula refuses to write over such a file (and records "
                "state.mismatch) until then. Keeps the version found in .nebula/adopted/ and records both hashes with the reason. "
                "scope.json is never taken as found: the scope the custody log recorded is put back (change it with case.scope).",
                schema({{"file", str("case.json | scope.json | findings.json | tasks.json | timeline.json")}, {"reason", str("what changed and why it is taken in")}},
                       {"file", "reason"}),
                Method::Write, true,
                [](const QJsonObject &p, Ctx &ctx) -> QJsonValue {
                    if (!leadOrExaminer(ctx.actor))
                        throw Refused("refused: taking a changed state file into the record is the lead's (or the examiner's), and this call is from " +
                                      ctx.actor + ": tell the lead");
                    return ctx.kase().adoptState(reqStr(p, "file"), reqStr(p, "reason"), ctx.actor);
                }};

    m << Method{"case.custody",
                "The custody log: who did what, when, with which tool and command. One page at a time, newest last: last=N entries "
                "(default 50, at most 100, and about 40 KB), before=SEQ for the page before an entry; truncated and next say when older "
                "entries are left and the call that gives them. action= (case.verify, or a prefix like web.), actor= and session= (the "
                "harness session in via) filter; "
                "compact=true gives each entry in one short line (seq, time, actor, action, outcome, id, params, error), fields= picks "
                "keys (seq,action,details.outcome). head is the log's last entry (seq and hash): the head to quote. after_close=true reads "
                "a closed case's post-closure journal instead.",
                schema({{"last", num("the newest N entries of the page (default 50, at most 100)")},
                        {"before", num("only entries before this seq: the next page back (next gives it)")},
                        {"action", str("only this action, or a prefix ending in . or * (web.)")}, {"actor", str("only this actor")},
                        {"session", str("only entries made in this harness session (via.session)")},
                        {"compact", boolean("one short line per entry")},
                        {"fields", arr("only these keys of each entry: seq, time, actor, action, details, prev, hash, details.<key>")},
                        {"after_close", boolean("a closed case's post-closure journal, not the custody log")}}),
                Method::Read, true,
                [](const QJsonObject &p, Ctx &ctx) -> QJsonValue {
                    Case &c = ctx.kase();
                    if (p["after_close"].toBool()) return custodyPage(c.afterClose(), p, Case::kAfterCloseFile);
                    QJsonObject out = custodyPage(c.custody(0), p, "custody.log");
                    if (c.info()["status"].toString() == "closed") {
                        out["closed"] = true;
                        out["after_close_entries"] = c.afterClose().size();
                    }
                    return out;
                }};

    m << Method{"case.secrets",
                "Where credentials found in evidence (the case's register) appear in clear in what the team writes and what is recorded: "
                "the state files (by field: findings.F-003.summary), notes/, work/, reports/, every derived artifact's record and the files "
                "of artifacts begun with derived.begin, the custody log and the post-closure journals. Each place gives the file, the field "
                "or line, and the value's fingerprint and length as nebula's masks show them (match: value, or prefix when only its "
                "start is there), never the value. Use it instead of typing a value, or part of one, into a command (grep 'AKIA...') to "
                "see where it appears. all=true also looks for values callers gave in their steps. Evidence and what tools made from it "
                "hold such values by nature and are not read.",
                schema({{"all", boolean("also values callers gave in their steps, not only credentials found in evidence")}}), Method::Read, true,
                [](const QJsonObject &p, Ctx &ctx) -> QJsonValue { return ctx.kase().secretPlaces(p["all"].toBool()); }};

    // evidence
    m << Method{"evidence.add",
                "Acquires a file as evidence: copies it into the case, verifies the copy, records SHA-256/SHA-1/MD5, size, source and "
                "method, makes it read-only and logs the acquisition. The same bytes already in the case are reported as a duplicate, not stored twice.",
                schema({{"path", str("file to acquire")}, {"description", str("what it is")}, {"source", str("where it came from (default: its path)")},
                        {"method", str("how it was obtained (default: copy)")}, {"acquired_from", str("device, host or person it came from")}},
                       {"path"}),
                Method::Write, true,
                [](const QJsonObject &p, Ctx &ctx) -> QJsonValue {
                    QJsonObject meta;
                    for (const char *k : {"description", "source", "method", "acquired_from"})
                        if (p.contains(k)) meta[k] = p[k].toString();
                    return ctx.kase().addEvidenceFile(absPath(ctx, p["path"].toString()), meta, ctx.actor);
                }};
    m << Method{"evidence.list", "Every piece of evidence: id, name, size, SHA-256, source, method, when it was acquired.",
                schema({}), Method::Read, true,
                [](const QJsonObject &, Ctx &ctx) -> QJsonValue {
                    QJsonArray out;
                    for (const QJsonValue &v : ctx.kase().evidence()) out << compactEvidence(v.toObject());
                    return out;
                }};
    m << Method{"evidence.get", "The full record of one piece of evidence, with the absolute path of its read-only original.",
                schema({{"id", str("evidence id (E-0001)")}}, {"id"}), Method::Read, true,
                [](const QJsonObject &p, Ctx &ctx) -> QJsonValue {
                    QJsonObject e = ctx.kase().evidenceItem(p["id"].toString());
                    e["path"] = ctx.kase().path(e["file"].toString());
                    return e;
                }};
    m << Method{"evidence.transfer",
                "Records a handover of a piece of evidence (chain of custody): who gave it (from), who received it (to), why, and how. "
                "The original's SHA-256 is checked again at the handover: a changed original is refused. The record itself never changes.",
                schema({{"id", str("evidence id (E-0001)")}, {"from", str("who hands it over (name, role or organization)")},
                        {"to", str("who receives it")}, {"reason", str("why it changes hands")},
                        {"method", str("how: in person, courier, upload, ... (optional)")}, {"location", str("where (optional)")},
                        {"reference", str("a form or ticket for the handover (optional)")}},
                       {"id", "from", "to", "reason"}),
                Method::Write, true,
                [](const QJsonObject &p, Ctx &ctx) -> QJsonValue {
                    QJsonObject handover = p;
                    handover.remove("id");
                    handover.remove("case");
                    return ctx.kase().transferEvidence(reqStr(p, "id"), handover, ctx.actor);
                }};

    m << Method{"derived.list", "Derived artifacts (what tools made from evidence): id, kind, status, inputs, tool and version, files, summary, "
                "who began it (begun_by, and begun_session: the harness session, when it said one) and its folder (dir, as derived.get's path).",
                schema({{"kind", str("only this kind")}}), Method::Read, true,
                [](const QJsonObject &p, Ctx &ctx) -> QJsonValue {
                    QJsonArray out;
                    for (const QJsonValue &v : ctx.kase().derived()) {
                        const QJsonObject d = v.toObject();
                        if (p.contains("kind") && d["kind"].toString() != p["kind"].toString()) continue;
                        // the folder the artifact is in, open or not (an open one's record names no folder yet)
                        QJsonObject o{{"id", d["id"]}, {"kind", d["kind"]}, {"status", d["status"]}, {"inputs", d["inputs"]}, {"tool", d["tool"]},
                                      {"tool_version", d["tool_version"]}, {"files", d["files"]}, {"summary", d["summary"]},
                                      {"dir", ctx.kase().derivedDir(d["id"].toString())}};
                        for (const char *k : {"begun_by", "begun_session"})
                            if (d.contains(k)) o[k] = d[k];
                        out << o;
                    }
                    return out;
                }};
    m << Method{"derived.get", "The full record of a derived artifact (command, tool version, inputs, who began it: begun_by and begun_session, "
                "manifest hash) and its folder (path).",
                schema({{"id", str("derived id (D-0001)")}}, {"id"}), Method::Read, true,
                [](const QJsonObject &p, Ctx &ctx) -> QJsonValue {
                    QJsonObject d = ctx.kase().derivedItem(p["id"].toString());
                    d["path"] = ctx.kase().derivedDir(p["id"].toString());
                    return d;
                }};

    m << Method{"derived.begin",
                "Opens a derived artifact for work no adapter does (tshark on a sealed pcap, a script of your own): a folder "
                "derived/D-xxxx-<kind>/ with its inputs, tool and command recorded now, and who began it (begun_by; begun_session, the "
                "harness session, when it says one). Write only into that folder, then derived.seal it (or derived.fail it when the tool "
                "failed). Returns {id, dir}, dir relative to the case folder (derived/D-0002-<kind>).",
                schema({{"kind", str("what it holds, one word: tshark, notes, decrypted-db, ...")},
                        {"inputs", arr("evidence and derived ids it is made from (E-0001, D-0003)")},
                        {"tool", str("the tool you will run")}, {"tool_version", str("its version")},
                        {"command", str("the command, as you run it")}, {"summary", str("what the artifact will hold")}},
                       {"kind", "inputs"}),
                Method::Write, true,
                [](const QJsonObject &p, Ctx &ctx) -> QJsonValue {
                    Case &c = ctx.kase();
                    const QStringList inputs = strList(p, "inputs");
                    for (const QString &id : inputs) {
                        // an artifact without a known origin is not part of the chain of custody
                        if (id.startsWith("E-")) c.evidenceItem(id);
                        else if (id.startsWith("D-")) c.derivedItem(id);
                        else throw Error("inputs are evidence or derived ids (E-0001, D-0003), not '" + id.left(80) + "'");
                    }
                    QJsonObject meta{{"inputs", QJsonArray::fromStringList(inputs)}, {"begun_by", ctx.actor}};
                    // the session the harness says the call came from: a harness lets only that session write into the folder
                    if (!ctx.session.trimmed().isEmpty()) meta["begun_session"] = ctx.session.trimmed();
                    for (const char *k : {"tool", "tool_version", "summary"})
                        if (!p[k].toString().trimmed().isEmpty()) meta[k] = p[k].toString().trimmed();
                    // the command is kept with the artifact: credentials typed into it are not
                    if (!p["command"].toString().trimmed().isEmpty()) meta["command"] = Patterns::redactText(p["command"].toString().trimmed());
                    const QString dir = c.beginDerived(reqStr(p, "kind"), meta);
                    return QJsonObject{{"id", QFileInfo(dir).fileName().section('-', 0, 1)}, {"dir", QDir(c.dir()).relativeFilePath(dir)}};
                }};

    m << Method{"derived.seal",
                "Seals an open derived artifact once the tool writing into it is done (a pane started by frida.run, proxy.start, "
                "native.gdb, derived.begin ...): records a SHA-256 manifest of its files so later changes are detected. summary says what "
                "it holds. An artifact is sealed once; a failed one stays as it is.",
                schema({{"id", str("derived id (D-0001)")}, {"summary", str("what the artifact holds")}}, {"id"}), Method::Write, true,
                [](const QJsonObject &p, Ctx &ctx) -> QJsonValue {
                    Case &c = ctx.kase();
                    const QString id = reqStr(p, "id");
                    const QJsonObject d = c.derivedItem(id);
                    if (d["status"].toString() == "failed" || d["failed"].toBool())
                        throw Error(id + " failed (" + d["reason"].toString().left(200) + "): a failed artifact is kept as it is; begin a new one");
                    if (d["status"].toString() == "sealed") throw Error(id + " is already sealed");
                    QJsonObject meta;
                    if (!p["summary"].toString().trimmed().isEmpty()) meta["summary"] = p["summary"].toString().trimmed();
                    return c.sealDerived(c.derivedDir(id), meta, ctx.actor);
                }};

    m << Method{"derived.fail",
                "Closes an open derived artifact whose tool failed: status failed with the reason, and a manifest of what it holds (a "
                "failed attempt stays part of the record). Findings cannot be verified on it.",
                schema({{"id", str("derived id (D-0001)")}, {"reason", str("what went wrong")}}, {"id", "reason"}), Method::Write, true,
                [](const QJsonObject &p, Ctx &ctx) -> QJsonValue {
                    Case &c = ctx.kase();
                    const QString id = reqStr(p, "id");
                    c.failDerived(c.derivedDir(id), reqStr(p, "reason"), {}, ctx.actor);
                    return c.derivedItem(id);
                }};

    m << Method{"derived.annotate",
                "Adds a correction or an annotation to a sealed or failed artifact without touching it (a summary that turned out wrong, "
                "a caveat): kept in the custody log and shown with the artifact (derived.get annotations) and in the report.",
                schema({{"id", str("derived id (D-0001)")}, {"text", str("the correction or annotation, in plain words")},
                        {"type", str("correction | annotation (default annotation)")}},
                       {"id", "text"}),
                Method::Write, true,
                [](const QJsonObject &p, Ctx &ctx) -> QJsonValue {
                    return ctx.kase().annotateDerived(reqStr(p, "id"), p["type"].toString(), p["text"].toString(), ctx.actor);
                }};

    // findings
    const QJsonObject findingProps{
        {"title", str("one line: what is true")}, {"summary", str("the finding, in plain words, with what supports it")},
        {"severity", str("info | low | medium | high | critical")}, {"category", str("standard reference, e.g. WSTG-ATHN-04, MASVS-NETWORK-1, CWE-295")},
        {"evidence", arr("evidence and derived ids that support it (E-0001, D-0003)")},
        {"steps", arr("how to reproduce or re-check it, step by step (a text is one step, never split at its commas; one per line for several)")},
        {"confidence", str("low | medium | high: how sure you are, said by you (unstated when not given)")},
        {"hypothesis", str("the hypothesis it tests, and the alternatives ruled out")},
        {"impact", str("what it means")}, {"recommendation", str("what to do about it")}};
    m << Method{"finding.add",
                "Records a finding as a draft, tied to the evidence that supports it. A reviewer (another role) must verify it before it "
                "counts in the report. State facts the evidence shows; put interpretation in hypothesis and confidence.",
                schema(findingProps, {"title", "summary", "evidence"}), Method::Write, true,
                [](const QJsonObject &p, Ctx &ctx) -> QJsonValue {
                    QJsonObject f = p;
                    f.remove("case");
                    return ctx.kase().addFinding(f, ctx.actor, ctx.pane(), ctx.session);
                }};
    QJsonObject updProps = findingProps;
    updProps["id"] = str("finding id (F-001)");
    updProps["status"] = str("draft | withdrawn");
    m << Method{"finding.update",
                "Changes a finding. A reviewed finding (verified, refuted or needs-work) whose content changes goes back to draft for a "
                "new review.",
                schema(updProps, {"id"}), Method::Write, true,
                [](const QJsonObject &p, Ctx &ctx) -> QJsonValue {
                    QJsonObject patch = p;
                    patch.remove("id");
                    patch.remove("case");
                    return ctx.kase().updateFinding(p["id"].toString(), patch, ctx.actor, ctx.pane(), ctx.session);
                }};
    m << Method{"finding.review",
                "Independent review of a finding by the reviewer (or the examiner), never its author: verified (the evidence shows it and "
                "you reproduced or re-checked it), refuted (it does not hold), or needs-work. notes say what you checked and how: at "
                "least 40 characters naming at least one evidence or derived id the finding cites for verified, at least 20 for "
                "refuted and needs-work. Refused for its author, anyone who changed it, calls from their panes or harness sessions, and "
                "sessions those sessions started. A later review supersedes; none is deleted.",
                schema({{"id", str("finding id")}, {"verdict", str("verified | refuted | needs-work")},
                        {"notes", str("what you checked and how; for verified, name the E-/D- ids you re-checked")}},
                       {"id", "verdict", "notes"}),
                Method::Write, true,
                [](const QJsonObject &p, Ctx &ctx) -> QJsonValue {
                    // the review gate: the reviewer role, or the person at the window
                    if (ctx.actor != "reviewer" && ctx.actor != "examiner")
                        throw Refused("refused: findings are reviewed by the reviewer (or the examiner), and this call is from " + ctx.actor +
                                      ": ask the lead to have the reviewer check it");
                    Case &c = ctx.kase();
                    const QString id = reqStr(p, "id"), verdict = p["verdict"].toString().trimmed(), notes = p["notes"].toString().trimmed();
                    QJsonObject f;
                    for (const QJsonValue &v : c.findings())
                        if (v.toObject()["id"].toString() == id) f = v.toObject();
                    // a verdict says what was checked: a verification names what it re-checked among what the finding cites
                    if (!f.isEmpty() && verdict == "verified") {
                        QStringList cites;
                        for (const QJsonValue &x : f["evidence"].toArray()) cites << x.toString();
                        bool named = false;
                        static const QRegularExpression ids("\\b[ED]-\\d+\\b");
                        for (auto it = ids.globalMatch(notes); it.hasNext();) named |= cites.contains(it.next().captured());
                        if (notes.size() < 40 || !named)
                            throw Refused("refused: a verification says what was re-checked: notes of at least 40 characters that name at least one of "
                                          "the ids " + id + " cites (" + cites.join(", ") + ") and how it was checked");
                    } else if (!f.isEmpty() && (verdict == "refuted" || verdict == "needs-work") && notes.size() < 20) {
                        throw Refused("refused: a " + verdict + " review says why, in notes of at least 20 characters: what does not hold, or what "
                                      "is missing");
                    }
                    return c.reviewFinding(id, verdict, notes, ctx.actor, ctx.pane(), ctx.session, ctx.parentSession);
                }};
    m << Method{"finding.list",
                "Findings, optionally only one status (draft, verified, refuted, needs-work, withdrawn) or severity. By default one short "
                "summary each (id, title, severity, status, the last review's verdict, evidence ids, review_stale when the review no "
                "longer holds); id=F-003 gives that finding in full, full=true every one in full (10 a page). One page at a time: "
                "truncated and next say when more are left and the call that gives them (after=).",
                schema({{"status", str("only this status")}, {"severity", str("only this severity")}, {"id", str("one finding, in full (F-003)")},
                        {"full", boolean("every finding in full, not the summary (10 a page)")},
                        {"after", str("the page after this finding id (next gives it)")},
                        {"limit", num("findings per page (default 100 summaries or 10 in full; at most 200 or 50)")}}),
                Method::Read, true,
                [](const QJsonObject &p, Ctx &ctx) -> QJsonValue {
                    const QJsonArray all = ctx.kase().findings();
                    const QString id = p["id"].toString().trimmed();
                    if (!id.isEmpty()) {
                        for (const QJsonValue &v : all)
                            if (v.toObject()["id"].toString() == id)
                                return QJsonObject{{"findings", QJsonArray{v}}, {"form", "full"}, {"shown", 1}, {"matching", 1}, {"total", all.size()},
                                                   {"truncated", false}};
                        throw Error("no finding " + id + " in this case (finding.list lists them)");
                    }
                    const bool full = p["full"].toBool();
                    const int maxLimit = full ? 50 : 200;
                    const int limit = std::clamp(p.contains("limit") ? p["limit"].toInt() : (full ? 10 : 100), 1, maxLimit);
                    const QString after = p["after"].toString().trimmed();
                    QList<QJsonObject> match;
                    bool past = after.isEmpty();
                    for (const QJsonValue &v : all) {
                        const QJsonObject f = v.toObject();
                        if (!past) {
                            past = f["id"].toString() == after;
                            continue;
                        }
                        if (p.contains("status") && f["status"].toString() != p["status"].toString()) continue;
                        if (p.contains("severity") && f["severity"].toString() != p["severity"].toString()) continue;
                        match << f;
                    }
                    if (!past) throw Error("no finding " + after + " in this case (after= takes the id that ended the last page)");
                    QJsonArray out;
                    qsizetype bytes = 0, shown = 0;
                    for (; shown < match.size() && shown < limit; ++shown) {
                        const QJsonObject f = full ? match[shown] : findingSummary(match[shown]);
                        const qsizetype n = QJsonDocument(f).toJson(QJsonDocument::Compact).size();
                        if (!out.isEmpty() && bytes + n > kListBudget) break;
                        bytes += n;
                        out << f;
                    }
                    QJsonObject r{{"findings", out}, {"form", full ? "full" : "summary"}, {"shown", out.size()}, {"matching", match.size()},
                                  {"total", all.size()}, {"truncated", shown < match.size()}};
                    if (shown < match.size()) {
                        QStringList next{"finding.list", "after=" + match[shown - 1]["id"].toString()};
                        for (const char *k : {"status", "severity"})
                            if (p.contains(k)) next << QString(k) + "=" + p[k].toString();
                        if (full) next << "full=true";
                        if (p.contains("limit")) next << "limit=" + QString::number(limit);
                        r["next"] = next.join(' ');
                        r["note"] = QString("%1 more matching finding(s) not shown: %2").arg(match.size() - shown).arg(r["next"].toString());
                    }
                    if (!full) r["full_note"] = "summaries: finding.list id=F-... gives one finding in full";
                    return r;
                }};

    // timeline
    m << Method{"timeline.add", "Adds a dated event reconstructed from evidence (a request, a log line, a file time). time is ISO 8601 with its offset.",
                schema({{"time", str("ISO 8601, e.g. 2026-12-17T14:03:11Z")}, {"description", str("what happened")},
                        {"source", arr("the evidence and derived ids it comes from (E-0001, or several)")}, {"kind", str("request, log, file, install, user, ...")}},
                       {"time", "description"}),
                Method::Write, true,
                [](const QJsonObject &p, Ctx &ctx) -> QJsonValue { return ctx.kase().addEvent(p, ctx.actor); }};
    m << Method{"timeline.list", "The case timeline, in time order.", schema({}), Method::Read, true,
                [](const QJsonObject &, Ctx &ctx) -> QJsonValue { return ctx.kase().timeline(); }};

    // tasks
    m << Method{"task.add",
                "Adds a task to the team board, for a role (lead, web, mobile-static, mobile-dynamic, network, native, reviewer, reporter). "
                "A reviewer task that lists findings (findings=F-003,F-004) is a review task: each finding.review of a finding it lists "
                "marks it there (reviewed), and the task is done, with the verdicts as its result, once every finding it lists has one.",
                schema({{"title", str("what to do")}, {"role", str("role that should do it")}, {"detail", str("context, inputs, what done looks like")},
                        {"depends", arr("task ids that must be done first")},
                        {"findings", arr("for a review task: the finding ids it covers (F-003, or several)")}},
                       {"title"}),
                Method::Write, true,
                [](const QJsonObject &p, Ctx &ctx) -> QJsonValue { return ctx.kase().addTask(p, ctx.actor); }};
    m << Method{"task.update",
                "Claims, blocks, completes or drops a task (status open|claimed|blocked|done|dropped) and records its result. A task "
                "someone else holds (claimed or blocked by them) is theirs to change; only the lead (or the examiner) can take it "
                "over, or claim or finish one before its dependencies are done, with force=true (recorded, with whom it was taken "
                "from). A dropped task says why (reason=). A task set back to open is nobody's. A review task needs no update from "
                "the reviewer: finding.review marks it and finishes it (see task.add).",
                schema({{"id", str("task id (T-001)")}, {"status", str("open | claimed | blocked | done | dropped")},
                        {"result", str("what came of it: ids of evidence, derived artifacts, findings")},
                        {"notes", str("notes on the task")}, {"role", str("the role it is for")}, {"title", str("what to do")}, {"detail", str("context, inputs, what done looks like")},
                        {"reason", str("why it is dropped (required with status=dropped)")},
                        {"findings", arr("the finding ids a review task covers (replaces the list)")},
                        {"force", boolean("the lead's: take over a task someone else holds, or claim/finish it before its dependencies are done (recorded)")}},
                       {"id"}),
                Method::Write, true,
                [](const QJsonObject &p, Ctx &ctx) -> QJsonValue {
                    QJsonObject patch = p;
                    patch.remove("id");
                    patch.remove("case");
                    return ctx.kase().updateTask(p["id"].toString(), patch, ctx.actor);
                }};
    m << Method{"task.list", "The team board, optionally only one role or status.",
                schema({{"role", str("only this role")}, {"status", str("only this status")}}), Method::Read, true,
                [](const QJsonObject &p, Ctx &ctx) -> QJsonValue {
                    QJsonArray out;
                    for (const QJsonValue &v : ctx.kase().tasks()) {
                        const QJsonObject t = v.toObject();
                        if (p.contains("role") && t["role"].toString() != p["role"].toString()) continue;
                        if (p.contains("status") && t["status"].toString() != p["status"].toString()) continue;
                        out << t;
                    }
                    return out;
                }};

    // what the agent's harness saw it do outside nebula's methods
    m << Method{"activity.record",
                "Records an action the agent's harness observed outside nebula's methods (for the harness, not the agent): a shell "
                "command (command, exit, cwd), a fetch or search (url, query), an edit (path), a subagent (agent, child_session), an "
                "approval (action, reply), a session, or a step the harness blocked (reason). Credentials are masked. Allowed on a "
                "closed case too: what happened is recorded whatever the case's state.",
                schema({{"kind", str("shell | fetch | search | edit | write | subagent | approval | session | blocked | isolation | result | other")},
                        {"summary", str("one line: what happened")}, {"command", str("a shell command, as run")}, {"exit", num("its exit code")},
                        {"cwd", str("where it ran")}, {"url", str("a URL fetched")}, {"query", str("a search query")}, {"path", str("a file edited or written")},
                        {"agent", str("a subagent's agent id")}, {"child_session", str("a subagent's session")}, {"action", str("what an approval was for")},
                        {"reply", str("the approval's answer: once | always | reject")}, {"reason", str("why the harness blocked a step")},
                        {"tool", str("the harness's tool name")}, {"details", QJsonObject{{"type", "object"}, {"description", "anything else the harness saw"}}}},
                       {"kind"}),
                Method::Write, true,
                [](const QJsonObject &p, Ctx &) -> QJsonValue {
                    // the dispatcher's entry is the record (params masked, with who and through which harness)
                    const QString kind = reqStr(p, "kind").toLower();
                    static const QRegularExpression word("^[a-z][a-z0-9._-]{0,39}$");
                    if (!word.match(kind).hasMatch()) throw Error("kind is one short word (shell, fetch, search, edit, write, subagent, approval, session, blocked, isolation, result, other)");
                    return QJsonObject{{"recorded", true}, {"kind", kind}};
                }};
    return m;
}

// --- the nebula socket -----------------------------------------------------------------------------------------

Api socketApi(int timeoutMs) {
    return [timeoutMs](const QString &method, const QJsonObject &params) -> QJsonValue {
        QLocalSocket sock;
        sock.connectToServer(Paths::socket());
        if (!sock.waitForConnected(1500)) throw Error("nebula is not running (cannot connect to " + Paths::socket() + ")");
        sock.write(QJsonDocument(QJsonObject{{"id", 1}, {"method", method}, {"params", params}}).toJson(QJsonDocument::Compact) + '\n');
        QByteArray buf;
        QDeadlineTimer deadline(timeoutMs);
        while (!deadline.hasExpired()) {
            if (!sock.bytesAvailable() && !sock.waitForReadyRead(200)) {
                if (sock.state() != QLocalSocket::ConnectedState) break;
                continue;
            }
            buf += sock.readAll();
            int nl;
            while ((nl = buf.indexOf('\n')) >= 0) {
                const QJsonObject o = QJsonDocument::fromJson(buf.left(nl)).object();
                buf.remove(0, nl + 1);
                if (o.contains("event")) continue;
                if (!o["ok"].toBool()) throw Error(o["error"].toString());
                return o["result"];
            }
        }
        throw Error("no answer from nebula for " + method);
    };
}

// --- command line -----------------------------------------------------------------------------------------------

namespace {

QString readStdin() {
    std::string all, line;
    while (std::getline(std::cin, line)) all += line + "\n";
    if (!all.empty() && all.back() == '\n') all.pop_back();
    return QString::fromStdString(all);
}

// One JSON document on stdout, for programs (methods, call)
void printJson(const QJsonValue &v) {
    const QByteArray out = v.isArray() ? QJsonDocument(v.toArray()).toJson(QJsonDocument::Compact) : QJsonDocument(v.toObject()).toJson(QJsonDocument::Compact);
    std::fwrite(out.constData(), 1, size_t(out.size()), stdout);
    std::fputc('\n', stdout);
    std::fflush(stdout);
}

QString kindName(Method::Kind k) { return k == Method::Active ? QStringLiteral("active") : k == Method::Write ? QStringLiteral("write") : QStringLiteral("read"); }

// `methods`: every method as a program registers it as a tool
int printMethods() {
    QJsonArray out;
    for (const Method &m : allMethods())
        out << QJsonObject{{"name", m.name}, {"tool", QString(m.name).replace('.', '_')}, {"summary", m.summary}, {"kind", kindName(m.kind)},
                           {"needs_case", m.needsCase}, {"schema", m.schema}};
    printJson(out);
    return 0;
}

// `call <method>`: the parameters as one JSON object on stdin, the answer as one JSON document on stdout. Exit 0, 3
// refused, 1 error, 2 bad usage.
int callJson(const QStringList &args, Api api) {
    const auto fail = [](int code, const QString &error, bool refused = false) {
        printJson(QJsonObject{{"ok", false}, {"refused", refused}, {"error", error}});
        return code;
    };
    if (args.size() != 2) return fail(2, "usage: nebula fx call <method>, with the parameters as one JSON object on stdin");
    if (!findMethod(args[1])) return fail(2, "unknown method: " + args[1] + " (`nebula fx methods` lists them)");
    const QByteArray in = QString(readStdin()).trimmed().toUtf8();
    QJsonObject params;
    if (!in.isEmpty()) {
        QJsonParseError err;
        const QJsonDocument d = QJsonDocument::fromJson(in, &err);
        if (err.error != QJsonParseError::NoError || !d.isObject())
            return fail(2, "the parameters on stdin are not one JSON object" + (err.error != QJsonParseError::NoError ? ": " + err.errorString() : QString()));
        params = d.object();
    }
    Ctx ctx = Ctx::fromEnvironment(std::move(api));
    try {
        printJson(QJsonObject{{"ok", true}, {"result", call(args[1], params, ctx)}});
        return 0;
    } catch (const Refused &e) {
        return fail(3, e.message(), true);
    } catch (const Error &e) {
        return fail(1, e.message());
    } catch (const std::exception &e) {
        return fail(1, QString::fromUtf8(e.what()));
    }
}

// JSON when it parses (numbers, booleans, objects), else the text
QJsonValue jsonOrText(const QString &v) {
    QJsonParseError err;
    const QJsonDocument d = QJsonDocument::fromJson("[" + v.toUtf8() + "]", &err);
    if (err.error == QJsonParseError::NoError && d.array().size() == 1) return d.array().first();
    return v;
}

// A command-line value as the parameter's type. Text parameters keep the text as typed: reference=4711, title=2026,
// serial=0123 and id=1 stay strings. Lists are a JSON array or comma-separated text (strList splits it); numbers in
// a JSON list keep the digits they were typed with. Numbers, booleans, objects and parameters the method does not
// declare are JSON when they parse.
QJsonValue cliValue(const QString &raw, const QJsonObject &prop) {
    const QString type = prop["type"].toString();
    if (type == "string") return raw;
    if (type != "array") return jsonOrText(raw);
    const QString t = raw.trimmed();
    if (!t.startsWith('[') || !t.endsWith(']')) return raw;
    QJsonParseError err;
    const QJsonDocument d = QJsonDocument::fromJson(t.toUtf8(), &err);
    if (err.error == QJsonParseError::NoError && d.isArray()) {
        bool numbers = false, nested = false;
        for (const QJsonValue &x : d.array()) {
            numbers |= x.isDouble();
            nested |= x.isArray() || x.isObject();
        }
        if (nested || !numbers) return d.array();
    }
    // [12345678901234567890, 0123]: a JSON number would lose digits (or not parse), so the items are taken as typed
    QJsonArray a;
    for (QString part : t.mid(1, t.size() - 2).split(',')) {
        part = part.trimmed();
        if (part.size() >= 2 && part.startsWith('"') && part.endsWith('"')) {
            const QJsonValue v = jsonOrText(part);
            part = v.isString() ? v.toString() : part.mid(1, part.size() - 2);
        }
        if (!part.isEmpty()) a << part;
    }
    return a;
}

QString firstSentence(const QString &s) {
    const int dot = s.indexOf(". ");
    return dot > 0 ? s.left(dot + 1) : s;
}

void printHelp() {
    std::puts("usage: nebula fx <method> [key=value ...]     run a forensic method (key=@- reads the value from stdin)\n"
              "       nebula fx help <method>               what a method does and its parameters\n"
              "       nebula fx --help                      this list\n"
              "       nebula fx methods                     every method as JSON (name, tool, summary, kind, needs_case, schema)\n"
              "       nebula fx call <method>               parameters as one JSON object on stdin, the answer as one JSON document\n"
              "                                             (exit 0, 3 refused, 1 error, 2 bad usage)\n\n"
              "Values take the parameter's type: text as typed (reference=4711 stays text), numbers and booleans as JSON, lists\n"
              "as a JSON array or comma-separated. The case is case=DIR, else $NEBULA_CASE, else the case containing the current\n"
              "directory. Actions are recorded in the case's custody log under $NEBULA_ROLE (default: examiner, or agent:pane-N\n"
              "inside a nebula pane). case.verify exits with 4 when the case does not verify.\n");
    QString ns;
    for (const Method &m : allMethods()) {
        const QString n = m.name.section('.', 0, 0);
        if (n != ns) {
            std::printf("\n%s\n", qPrintable(n));
            ns = n;
        }
        const char *mark = m.kind == Method::Active ? " [active]" : m.kind == Method::Write ? " [records]" : "";
        std::printf("  %-24s %s%s\n", qPrintable(m.name), qPrintable(firstSentence(m.summary).left(110)), mark);
    }
}

void printMethod(const Method &m) {
    std::printf("%s%s\n\n%s\n\nparameters:\n", qPrintable(m.name),
                m.kind == Method::Active ? "  [active: needs a valid authorization, checks its target against the scope]" : "",
                qPrintable(m.summary));
    const QJsonObject props = m.schema["properties"].toObject();
    const QJsonArray req = m.schema["required"].toArray();
    for (auto it = props.begin(); it != props.end(); ++it) {
        const QString type = it.value().toObject()["type"].toString();
        const QString kind = type == "array" ? "list" : type == "string" ? "text" : type;
        std::printf("  %-18s %s[%s] %s\n", qPrintable(it.key()), req.contains(it.key()) ? "(required) " : "", qPrintable(kind),
                    qPrintable(it.value().toObject()["description"].toString()));
    }
}

} // namespace

int runCli(const QStringList &args, Api api) {
    if (args.isEmpty() || args[0] == "-h" || args[0] == "--help") {
        printHelp();
        return args.isEmpty() ? 2 : 0;
    }
    if (args[0] == "methods") return printMethods();
    if (args[0] == "call") return callJson(args, std::move(api));
    if (args[0] == "help") {
        if (args.size() < 2) { printHelp(); return 0; }
        const Method *m = findMethod(args[1]);
        if (!m) { std::fprintf(stderr, "nebula fx: unknown method %s\n", qPrintable(args[1])); return 2; }
        printMethod(*m);
        return 0;
    }
    const QString method = args[0] == "doctor" ? "toolkit.doctor" : args[0];
    const Method *target = findMethod(method);
    const QJsonObject props = target ? target->schema["properties"].toObject() : QJsonObject();
    QJsonObject params;
    for (int i = 1; i < args.size(); ++i) {
        const int eq = args[i].indexOf('=');
        if (eq <= 0) { std::fprintf(stderr, "nebula fx: expected key=value, got '%s'\n", qPrintable(args[i])); return 2; }
        const QString key = args[i].left(eq), raw = args[i].mid(eq + 1);
        params[key] = cliValue(raw == "@-" ? readStdin() : raw, props[key].toObject());
    }
    Ctx ctx = Ctx::fromEnvironment(std::move(api));
    try {
        const QJsonValue r = call(method, params, ctx);
        if (r.isString()) std::printf("%s\n", qPrintable(r.toString()));
        else if (r.isArray()) std::printf("%s", QJsonDocument(r.toArray()).toJson(QJsonDocument::Indented).constData());
        else if (r.isObject()) std::printf("%s", QJsonDocument(r.toObject()).toJson(QJsonDocument::Indented).constData());
        else std::printf("%s\n", r.toBool(true) ? "ok" : "false");
        // a script or CI that checks the exit status must not take a case that fails its check for a sound one
        if (method == "case.verify" && r.isObject() && !r.toObject()["ok"].toBool()) return 4;
        return 0;
    } catch (const Error &e) {
        std::fprintf(stderr, "nebula fx: %s\n", e.what());
        return 1;
    }
}

QString mcpInstructions() {
    return "nebula is a forensic investigation workspace for web and mobile targets. Work inside a case (case_create, or a pane "
           "opened in a case directory): it holds the authorization and scope, the evidence (hashed, read-only), derived artifacts, "
           "findings, a task board and a hash-chained custody log of every step. Method: identify and acquire evidence first "
           "(evidence_add, web_acquire, android_pull_apk, proxy captures), examine copies with the tool adapters (apk_*, web_*, native_*, "
           "frida_*), record findings tied to evidence ids with finding_add, and have a different role verify them with finding_review "
           "before report_build. Work no adapter does goes into an artifact opened with derived_begin and closed with derived_seal "
           "(or derived_fail). Active steps (network, devices, app processes) are refused outside the recorded scope. Read the case's "
           "AGENTS.md and your role brief in .nebula/roles/ before starting. Show results with view_show; drive panes with the pane tools.";
}

} // namespace Fx
