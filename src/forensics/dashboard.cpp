#include "dashboard.h"
#include "case.h"
#include "fx.h"
#include "platform.h"
#include "report.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>

namespace Fx {

namespace {

// Component bodies are written as JSON, which is valid YAML: every string is quoted and escaped, so nothing a case
// holds (titles, notes, file names) can break the document. Text from the case goes only into table cells and
// titles, which the view draws as text; callout text is Markdown, so it holds only what this file writes.
QString block(const QString &component, const QJsonObject &body) {
    return "```nebula:" + component + "\n" + QString::fromUtf8(QJsonDocument(body).toJson(QJsonDocument::Compact)) + "\n```\n\n";
}

QString quoted(const QString &s) { return QString::fromUtf8(QJsonDocument(QJsonArray{s}).toJson(QJsonDocument::Compact)).mid(1).chopped(1); }

QJsonArray row(std::initializer_list<QJsonValue> cells) {
    QJsonArray r;
    for (const QJsonValue &c : cells) r << c;
    return r;
}

QString shortHash(const QString &h) { return h.isEmpty() ? QString() : h.left(16) + "…"; }

// Only the characters a value of this kind has: what is written into Markdown or the title never comes from the case
// as it is
QString only(const QString &s, const char *pattern, int max) {
    QString out = s;
    out.remove(QRegularExpression(QString::fromLatin1(pattern)));
    return out.left(max);
}

QString table(const QString &title, const QJsonArray &columns, const QJsonArray &rows) {
    QJsonObject body{{"columns", columns}, {"rows", rows}};
    if (!title.isEmpty()) body["title"] = title;
    return block("table", body);
}

QString orNone(const QString &s, const QString &none = "not recorded") { return s.trimmed().isEmpty() ? none : s; }

} // namespace

QString dashboardPath(const Case &c) { return c.path(".nebula/dashboard.neb"); }

QString renderDashboard(const Case &c) {
    const QJsonObject info = c.info(), scope = c.scope(), sum = c.summary();
    // text from the case and its log, with its paths short: the case folder relative, "~" for a home folder
    const QString root = QDir::cleanPath(QDir(c.dir()).absolutePath());
    const auto text = [&](const QJsonValue &v) -> QJsonValue { return v.isString() ? QJsonValue(Report::shortPaths(v.toString(), root)) : v; };
    const QJsonObject auth = scope["authorization"].toObject(), targets = scope["targets"].toObject();
    QString doc = "---\ntitle: " + quoted(only(info["id"].toString(), "[^A-Za-z0-9-]", 40) + " dashboard") + "\n---\n\n";

    // --- a closed case: where its record ends, and what was recorded apart since (Case::kAfterCloseFile)
    const QJsonObject closed = sum["closed"].toObject();
    if (!closed.isEmpty()) {
        const QJsonObject end = closed["custody_ends_at"].toObject(), last = closed["after_close_last"].toObject();
        QString t = QString("Its custody log ends at entry %1 (head %2): quote that head. Nothing else is recorded in it until the lead reopens "
                            "the case. %3 step(s) were recorded since in the post-closure journal (%4)")
                        .arg(end["seq"].toInt())
                        .arg(end["hash"].toString(), QString::number(closed["after_close_entries"].toInt()), Case::kAfterCloseFile);
        if (!last.isEmpty())
            t += QString(", the last %1 by %2 (%3)").arg(last["action"].toString(), last["actor"].toString(), last["outcome"].toString());
        doc += block("callout", {{"tone", "note"}, {"title", "The case is closed"}, {"text", t + "."}});
    }

    // --- the authorization: whether active steps may run, then what was recorded, as text
    const QString problem = c.authorizationProblem();
    doc += block("callout", {{"tone", problem.isEmpty() ? "success" : "danger"},
                             {"title", problem.isEmpty() ? "Authorized" : "Active steps are refused"},
                             {"text", problem.isEmpty() ? QStringLiteral("Active steps may reach the targets in scope below, and nothing else.")
                                                        : QStringLiteral("Steps that reach hosts, devices or app processes are refused until the "
                                                                         "authorization is complete and in force (the lead records it). Why: see below.")}});
    QJsonArray arows;
    if (!problem.isEmpty()) arows << row({"refused because", text(problem)});
    arows << row({"authorized by", orNone(auth["authorized_by"].toString())}) << row({"reference", orNone(auth["reference"].toString())})
          << row({"granted", orNone(auth["granted"].toString())}) << row({"expires", orNone(auth["expires"].toString(), "no end")});
    if (!auth["statement"].toString().trimmed().isEmpty()) arows << row({"statement", text(auth["statement"])});
    doc += table("Authorization", {"field", "value"}, arows);

    QJsonArray srows;
    for (const char *k : {"hosts", "packages", "devices"})
        for (const QJsonValue &x : targets[k].toArray())
            if (srows.size() < 200) srows << row({QString::fromLatin1(k).chopped(1), x.toString()});
    srows << row({"emulators", targets["lab_devices"].toBool(true) ? "in scope" : "not in scope"});
    for (const QJsonValue &r : scope["rules"].toArray()) srows << row({"rule", text(r.toString())});
    doc += table("Scope", {"kind", "target"}, srows);

    // --- counts
    const QJsonObject fs = sum["findings"].toObject(), ts = sum["tasks"].toObject(), sev = sum["severity"].toObject();
    const QJsonArray findings = c.findings();
    int stale = 0;
    for (const QJsonValue &v : findings) stale += v.toObject()["review_stale"].toBool() ? 1 : 0;
    const int high = sev["high"].toInt() + sev["critical"].toInt();
    QJsonArray items{
        QJsonObject{{"label", "Evidence"}, {"value", sum["evidence"].toInt()}, {"hint", QString("%1 derived").arg(sum["derived"].toInt())}},
        QJsonObject{{"label", "Verified findings"}, {"value", fs["verified"].toInt()}, {"tone", fs["verified"].toInt() ? "good" : "neutral"}},
        QJsonObject{{"label", "To review"}, {"value", fs["draft"].toInt() + fs["needs-work"].toInt()}, {"tone", fs["draft"].toInt() + fs["needs-work"].toInt() ? "bad" : "neutral"}}};
    if (stale) items << QJsonObject{{"label", "Stale reviews"}, {"value", stale}, {"tone", "bad"}, {"hint", "changed after they were verified"}};
    items << QJsonObject{{"label", "High or critical"}, {"value", high}, {"tone", high ? "bad" : "neutral"}}
          << QJsonObject{{"label", "Open tasks"}, {"value", ts["open"].toInt() + ts["claimed"].toInt() + ts["blocked"].toInt()}, {"hint", QString("%1 blocked").arg(ts["blocked"].toInt())}}
          << QJsonObject{{"label", "Custody entries"}, {"value", sum["custody_entries"].toInt()}};
    QJsonObject stats{{"items", items}};
    if (!info["title"].toString().trimmed().isEmpty()) stats["title"] = text(info["title"].toString().left(200));
    doc += block("stats", stats);

    // --- findings, the board, evidence, activity
    QJsonArray frows;
    for (const QJsonValue &v : findings) {
        const QJsonObject f = v.toObject();
        QStringList reviewers;
        for (const QJsonValue &r : f["reviews"].toArray()) reviewers << r.toObject()["reviewer"].toString();
        QStringList ev;
        for (const QJsonValue &e : f["evidence"].toArray()) ev << e.toString();
        const QString review = f["review_stale"].toBool() ? "stale: " + f["review_stale_reason"].toString() : QString();
        frows << row({f["id"], f["severity"], f["status"], text(f["title"]), f["author"], reviewers.join(", "), ev.join(" "), text(review)});
    }
    if (!frows.isEmpty())
        doc += "## Findings\n\n" + table({}, {"id", "severity", "status", "title", "author", "reviewed by", "evidence", "review"}, frows);

    QJsonArray trows;
    for (const QJsonValue &v : c.tasks()) {
        const QJsonObject t = v.toObject();
        trows << row({t["id"], t["role"], t["status"], text(t["title"]), t["claimed_by"].toString(t["created_by"].toString()), text(t["result"].toString())});
    }
    if (!trows.isEmpty()) doc += "## Team board\n\n" + table({}, {"id", "role", "status", "title", "by", "result"}, trows);

    QJsonArray erows;
    const QJsonArray evidence = c.evidence();
    for (int i = 0; i < evidence.size() && i < 200; ++i) {
        const QJsonObject e = evidence[i].toObject();
        erows << row({e["id"], e["name"], e["size"], shortHash(e["sha256"].toString()), text(e["method"]), e["acquired_by"]});
    }
    if (!erows.isEmpty()) {
        doc += "## Evidence\n\n" + table({}, {"id", "name", "size", "sha256", "method", "by"}, erows);
        if (evidence.size() > 200) doc += QString("%1 more items: `nebula fx evidence.list`.\n\n").arg(evidence.size() - 200);
    }

    QJsonArray crows;
    const QJsonArray custody = c.custody(15);
    for (int i = custody.size() - 1; i >= 0; --i) {
        const QJsonObject e = custody[i].toObject();
        const QString outcome = e["details"].toObject()["outcome"].toString();
        crows << row({e["seq"], e["time"].toString().replace('T', ' ').left(19), e["actor"], e["action"], outcome});
    }
    if (!crows.isEmpty()) doc += "## Recent activity\n\n" + table({}, {"seq", "time (UTC)", "actor", "action", "outcome"}, crows);

    // --- integrity: the chain, the state files against it, reviews whose basis changed, files present
    const QJsonObject v = c.verify(false);
    const QJsonObject chain = v["chain"].toObject();
    QJsonArray prows;
    if (!chain["ok"].toBool()) prows << row({"custody log", text(chain["problem"].toString())});
    for (const char *section : {"state", "findings", "evidence", "derived"})
        for (const QJsonValue &x : v[section].toArray()) {
            const QJsonObject o = x.toObject();
            if (!o["ok"].toBool(true)) prows << row({text(o.contains("file") ? o["file"] : o["id"]), text(o["problem"].toString())});
        }
    for (const QJsonValue &n : v["notes"].toArray()) prows << row({"note", text(n.toString())});
    const bool clean = v["ok"].toBool() && chain["ok"].toBool();
    const QString head = only(chain["head"].toString(), "[^0-9a-f]", 64);
    doc += block("callout", {{"tone", clean ? "note" : "danger"},
                             {"title", clean ? "Custody chain intact" : chain["ok"].toBool() ? "Integrity problems" : "Custody chain broken"},
                             {"text", QString("%1 custody entries%2. This view checks the chain, the state files and the reviews; `case.verify` also "
                                              "re-hashes the evidence.")
                                          .arg(chain["entries"].toInt())
                                          .arg(head.isEmpty() ? QString() : ", head `" + head + "`")}});
    if (!prows.isEmpty()) doc += table("Integrity problems", {"item", "problem"}, prows);
    // the kit as kit.installed wrote it, or not: not a problem of the record, but who changed the agents' setup is worth asking
    QJsonArray krows;
    for (const QJsonValue &x : v["kit_drift"].toArray()) {
        const QJsonObject o = x.toObject();
        krows << row({text(o["file"]), text(o["problem"]), o["security"].toBool() ? "permissions, tools or code" : "instructions"});
    }
    if (!krows.isEmpty()) {
        doc += block("callout", {{"tone", "warning"},
                                 {"title", "Case kit changed"},
                                 {"text", v["warnings"].toArray().isEmpty() ? QString() : Report::shortPaths(v["warnings"].toArray().first().toString(), root)}});
        doc += table("Case kit changes", {"file", "change", "sets"}, krows);
    }
    return doc;
}

namespace {

// Why the dashboard cannot be written where it belongs, or "". It lives in the case's own .nebula folder: a link there
// (at .nebula or at the file, dangling or not) could lead the write out of the case, so it is never written through
// one, and the folder must really be the case's.
QString dashboardProblem(const Case &c) {
    const QString root = QDir::cleanPath(QDir(c.dir()).absolutePath());
    const QString link = Report::linkOnTheWay(root, dashboardPath(c));
    if (!link.isEmpty()) return link + " is a link; the dashboard is written only inside the case, never through a link";
    const QString canonicalRoot = QDir(root).canonicalPath();
    const QString folder = QFileInfo(c.path(".nebula")).canonicalFilePath();
    if (canonicalRoot.isEmpty() || folder != canonicalRoot + "/.nebula") return ".nebula is not the case's own folder";
    return {};
}

} // namespace

void writeDashboard(const Case &c) {
    const QString path = dashboardPath(c);
    const QString root = QDir::cleanPath(QDir(c.dir()).absolutePath());
    // Under the case lock, right before the write: .nebula is made and opened from the case root without following a
    // link (Platform::DirHandle), the new text is written to a file created exclusively in it (never through anything
    // at its name) and then takes the dashboard's name in one step, through the folder's handle, which replaces a link
    // there instead of following it. A view that has it open never reads half a file, and .nebula swapped for a link
    // after it was opened leads nothing out of the case.
    const auto commit = [&](const QByteArray &text) {
        Platform::DirHandle d;
        if (!d.open(root, ".nebula", true)) {
            using S = Platform::DirHandle::Status;
            if (d.status() == S::Link || d.status() == S::NotFolder) throw Refused("dashboard not written: " + d.error());
            throw Error("dashboard not written: " + d.error());
        }
        const QString problem = dashboardProblem(c);
        if (!problem.isEmpty()) throw Refused("dashboard not written: " + problem);
        const QString name = QFileInfo(path).fileName(), part = QFileInfo(Report::partName(path)).fileName();
        if (!d.writeNew(part, text)) throw Error(d.error());
        if (!d.rename(part, name)) {
            d.remove(part);
            throw Error(d.error());
        }
        // a folder moved away after it was opened holds what was written: taken back
        if (!d.stillThere()) {
            d.remove(name);
            throw Refused("dashboard not written: the case's .nebula folder changed while it was written");
        }
        d.sync();
    };
    // Drawn outside the case lock (it reads the whole log), committed under it only if no step was recorded
    // meanwhile; after two overtaken attempts it is drawn under the lock, where nothing can overtake it.
    for (int attempt = 0;; ++attempt) {
        const bool last = attempt >= 2;
        QString head;
        QByteArray text;
        if (!last) {
            head = c.custodyHead();
            text = renderDashboard(c).toUtf8();
        }
        bool written = false;
        c.locked([&] {
            if (last) text = renderDashboard(c).toUtf8();
            else if (c.custodyHead() != head) return;
            commit(text);
            written = true;
        });
        if (written) return;
    }
}

void refreshDashboard(const Case &c) {
    // only a dashboard that was opened, and only where it belongs: a link is not "opened", and nothing is written
    const QString path = dashboardPath(c);
    if (Report::isLink(c.path(".nebula")) || Report::isLink(path) || !QFileInfo(path).isFile()) return;
    try {
        writeDashboard(c);
    } catch (...) {
        // the dashboard is a convenience; a case that cannot be read right now is shown on the next change
    }
}

} // namespace Fx
