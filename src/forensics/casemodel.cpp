#include "casemodel.h"
#include "paths.h"
#include "case.h"
#include "team.h"
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QPointer>
#include <QSet>
#include <QThread>
#include <condition_variable>
#include <cstdio>
#include <mutex>

// The team as team.launch recorded it in the case's run state: one entry per role, sorted by role, with the pane, the
// agent CLI, and for opencode the harness's agent and session (what links the member to its transcript). Only those
// fields, each as text, since the file is in the case folder where anything can write it.
static QJsonArray teamOf(const Fx::Case &c) {
    QJsonArray out;
    const QJsonObject team = c.state()["team"].toObject();
    for (const QString &role : team.keys()) {   // keys() is sorted
        const QJsonObject m = team[role].toObject();
        QJsonObject member{{"role", role}};
        if (m["pane"].isDouble()) member["pane"] = m["pane"].toInt();
        for (const char *k : {"agent", "harness_agent", "session", "model", "started"}) {
            const QString v = m[QLatin1String(k)].toString().left(200);
            if (!v.isEmpty()) member[QLatin1String(k)] = v;
        }
        out << member;
    }
    return out;
}

// --- CaseList -----------------------------------------------------------------------------------------------------

CaseList::CaseList(const QString &key, QObject *parent) : QAbstractListModel(parent), m_key(key) {}

int CaseList::rowCount(const QModelIndex &parent) const { return parent.isValid() ? 0 : int(m_items.size()); }

QVariant CaseList::data(const QModelIndex &index, int role) const {
    if (!index.isValid() || index.row() >= m_items.size() || (role != RecordRole && role != Qt::DisplayRole)) return {};
    return m_items[index.row()];
}

QHash<int, QByteArray> CaseList::roleNames() const { return {{RecordRole, "record"}}; }

QVariantMap CaseList::get(int row) const { return row >= 0 && row < m_items.size() ? m_items[row].toMap() : QVariantMap(); }

QStringList CaseList::keysOf(const QVariantList &items) const {
    // keys are made unique (a repeated or missing id gets its position among its namesakes), so the diff is exact
    QStringList keys;
    QHash<QString, int> seen;
    for (const QVariant &v : items) {
        const QString k = v.toMap().value(m_key).toString();
        const int n = seen[k]++;
        keys << (n == 0 ? k : k + "#" + QString::number(n));
    }
    return keys;
}

void CaseList::update(const QVariantList &next) {
    const int before = count();
    const QStringList nextKeys = keysOf(next);
    const QSet<QString> keep(nextKeys.cbegin(), nextKeys.cend());
    for (int i = int(m_keys.size()) - 1; i >= 0; --i) {
        if (keep.contains(m_keys[i])) continue;
        beginRemoveRows({}, i, i);
        m_items.removeAt(i);
        m_keys.removeAt(i);
        endRemoveRows();
    }
    // every key left is in next: walk next and bring each row to its place
    for (int i = 0; i < nextKeys.size(); ++i) {
        if (i >= m_keys.size() || m_keys[i] != nextKeys[i]) {
            const int j = int(m_keys.indexOf(nextKeys[i], i + 1));
            if (j > i) {
                beginMoveRows({}, j, j, {}, i);
                m_items.move(j, i);
                m_keys.move(j, i);
                endMoveRows();
            } else {
                beginInsertRows({}, i, i);
                m_items.insert(i, next[i]);
                m_keys.insert(i, nextKeys[i]);
                endInsertRows();
                continue;
            }
        }
        if (m_items[i] != next[i]) {
            m_items[i] = next[i];
            emit dataChanged(index(i), index(i), {RecordRole});
        }
    }
    if (count() != before) emit countChanged();
}

// --- CaseModel ----------------------------------------------------------------------------------------------------

// What the model shares with its worker threads. The workers never touch the model: a call into the window is posted
// to the window's thread and waited for here, and closing wakes every waiting worker with an error.
struct CaseModel::Shared {
    std::mutex mutex;
    std::condition_variable wake;
    bool closing = false;
};

CaseModel::CaseModel(Fx::Api api, QObject *parent) : QObject(parent), m_shared(std::make_shared<Shared>()) {
    m_actor = Fx::Case::normalizeActor(qEnvironmentVariable("NEBULA_ROLE", "examiner"));
    if (m_actor.isEmpty()) m_actor = "examiner";
    // The window's automation API lives on the window's thread; actions run on worker threads, so their calls into it
    // are handed over and waited for. Neither side holds the model: it may be gone before the answer is.
    m_api = [shared = m_shared, home = thread(), api](const QString &method, const QJsonObject &params) -> QJsonValue {
        if (QThread::currentThread() == home) return api(method, params);
        struct Pending {
            QJsonValue out;
            QString error;
            bool done = false;
        };
        auto pending = std::make_shared<Pending>();
        QCoreApplication *app = QCoreApplication::instance();
        {
            std::lock_guard<std::mutex> l(shared->mutex);
            if (shared->closing || !app) throw Fx::Error("nebula is closing: " + method + " was not done");
        }
        QMetaObject::invokeMethod(app, [shared, pending, api, method, params] {
            QJsonValue out;
            QString error;
            bool closing;
            {
                std::lock_guard<std::mutex> l(shared->mutex);
                closing = shared->closing;
            }
            if (closing) {
                error = "nebula is closing: " + method + " was not done";
            } else {
                try {
                    out = api(method, params);
                } catch (const std::exception &e) {
                    error = QString::fromUtf8(e.what());
                    if (error.isEmpty()) error = "the window could not do " + method;
                }
            }
            std::lock_guard<std::mutex> l(shared->mutex);
            pending->out = out;
            pending->error = error;
            pending->done = true;
            shared->wake.notify_all();
        }, Qt::QueuedConnection);
        std::unique_lock<std::mutex> l(shared->mutex);
        shared->wake.wait(l, [&] { return pending->done || shared->closing; });
        if (!pending->done) throw Fx::Error("nebula is closing: " + method + " was not done");
        if (!pending->error.isEmpty()) throw Fx::Error(pending->error);
        return pending->out;
    };
    // agents write the case in bursts (a file, then the custody line): read it once they settle
    m_debounce.setSingleShot(true);
    m_debounce.setInterval(150);
    connect(&m_debounce, &QTimer::timeout, this, &CaseModel::reload);
    connect(&m_watcher, &QFileSystemWatcher::directoryChanged, &m_debounce, qOverload<>(&QTimer::start));
    connect(&m_watcher, &QFileSystemWatcher::fileChanged, &m_debounce, qOverload<>(&QTimer::start));
    // the window goes away before the model does: calls into it must fail from now on, not wait for it
    if (QCoreApplication::instance()) connect(QCoreApplication::instance(), &QCoreApplication::aboutToQuit, this, &CaseModel::close);
}

void CaseModel::close() {
    {
        std::lock_guard<std::mutex> l(m_shared->mutex);
        m_shared->closing = true;
    }
    m_shared->wake.notify_all();
}

CaseModel::~CaseModel() {
    close();
    // A running action finishes what it does on the case (and records it) before the model and the process go away;
    // its calls into the window now fail at once, so nothing it waits for needs this thread.
    QElapsedTimer waited;
    waited.start();
    bool told = false;
    for (QThread *t : std::as_const(m_workers)) {
        while (!t->wait(200)) {
            if (!told && waited.elapsed() > 2000) {
                std::fprintf(stderr, "nebula: waiting for %lld case action(s) to finish recording\n", static_cast<long long>(m_workers.size()));
                told = true;
            }
        }
        delete t;
    }
    m_workers.clear();
}

QVariantList CaseModel::roles() const { return Fx::roleList().toVariantList(); }

QString CaseModel::defaultCaseDir(const QString &title) const { return Fx::defaultCaseDir(title); }

void CaseModel::follow(const QString &dir) {
    m_followed = dir;
    const QString found = dir.isEmpty() ? QString() : Fx::Case::locate(dir);
    if (found == m_dir) return;
    setDir(found);
    reload();
}

void CaseModel::setDir(const QString &dir) {
    // The watches change only with the case: removing and adding a path again drops the events already queued for it
    if (!m_watcher.files().isEmpty()) m_watcher.removePaths(m_watcher.files());
    if (!m_watcher.directories().isEmpty()) m_watcher.removePaths(m_watcher.directories());
    m_dir = dir;
    m_error.clear();
    emit dirChanged();
}

void CaseModel::watch() {
    if (m_dir.isEmpty()) return;
    // the case's JSON files are replaced atomically (a change of the folder); the custody log grows in place. Paths
    // already watched stay as they are; one that appeared (custody.log, evidence/) or came back is added.
    const QStringList files = m_watcher.files(), dirs = m_watcher.directories();
    QStringList add;
    for (const QString &d : {m_dir, m_dir + "/evidence"})
        if (!dirs.contains(d) && QFileInfo(d).isDir()) add << d;
    if (!files.contains(m_dir + "/custody.log") && QFileInfo(m_dir + "/custody.log").isFile()) add << m_dir + "/custody.log";
    if (!add.isEmpty()) m_watcher.addPaths(add);
}

QString CaseModel::stamp() const {
    QString s;
    for (const char *f : {"custody.log", "case.json", "scope.json", "findings.json", "tasks.json", "timeline.json"}) {
        const QFileInfo fi(m_dir + "/" + f);
        s += QString("%1:%2:%3;").arg(f).arg(fi.size()).arg(fi.lastModified().toMSecsSinceEpoch());
    }
    return s;
}

void CaseModel::reload() {
    QVariantMap info;
    QVariantList findings, tasks, evidence, custody;
    QString error;
    const QString before = m_dir.isEmpty() ? QString() : stamp();
    if (!m_dir.isEmpty()) {
        try {
            auto c = Fx::Case::open(m_dir);
            if (c->dir() != m_dir) throw Fx::Error("the case moved");
            QJsonObject i = c->info();
            i["scope"] = c->scope();
            i["summary"] = c->summary();
            i["authorization_problem"] = c->authorizationProblem();
            i["team"] = teamOf(*c);
            info = i.toVariantMap();
            findings = c->findings().toVariantList();
            tasks = c->tasks().toVariantList();
            const QJsonArray ev = c->evidence();
            for (int k = ev.size() - 1; k >= 0; --k) evidence << ev[k].toVariant();
            // a closed case's activity goes on in its post-closure journal (what ran or was refused after the close):
            // its newest entries come first, marked, then the custody log, which ends at the closing entry
            if (i["status"].toString() == "closed") {
                const QJsonArray ac = c->afterClose(40);
                for (int k = ac.size() - 1; k >= 0; --k) {
                    QJsonObject e = ac[k].toObject();
                    e["after_close"] = true;
                    custody << e.toVariantMap();
                }
            }
            const QJsonArray cu = c->custody(40);
            for (int k = cu.size() - 1; k >= 0; --k) custody << cu[k].toVariant();
        } catch (const std::exception &e) {
            error = QString::fromUtf8(e.what());
        }
        if (!error.isEmpty() && Fx::Case::locate(m_dir) != m_dir) {
            // the case is gone (its folder removed or moved): follow what is left where the space is, if anything
            const QString found = m_followed.isEmpty() ? QString() : Fx::Case::locate(m_followed);
            if (found != m_dir) {
                setDir(found);
                reload();
                return;
            }
        }
    }
    m_error = error;
    m_info = info;
    m_findings.update(findings);
    m_tasks.update(tasks);
    m_evidence.update(evidence);
    m_custody.update(custody);
    watch();
    // a change that landed while this read the case may have been reported to watches that did not exist yet
    if (!m_dir.isEmpty() && stamp() != before) m_debounce.start();
    emit changed();
}

int CaseModel::run(const QString &method, const QVariantMap &params) {
    const int token = ++m_next;
    bool closing;
    {
        std::lock_guard<std::mutex> l(m_shared->mutex);
        closing = m_shared->closing;
    }
    if (closing) {
        QTimer::singleShot(0, this, [this, token] { emit done(token, {{"ok", false}, {"error", "nebula is closing"}}); });
        return token;
    }
    ++m_busy;
    emit busyChanged();
    const QJsonObject p = QJsonObject::fromVariantMap(params);
    const QString dir = m_dir, actor = m_actor;
    const Fx::Api api = m_api;
    QPointer<CaseModel> self(this);
    QThread *t = QThread::create([self, token, method, p, dir, actor, api] {
        QVariantMap reply;
        try {
            Fx::Ctx ctx;
            ctx.actor = actor;
            ctx.cwd = dir.isEmpty() ? Paths::home() : dir;
            ctx.api = api;
            if (!dir.isEmpty()) ctx.setCase(Fx::Case::open(dir));
            reply = {{"ok", true}, {"result", Fx::call(method, p, ctx).toVariant()}};
        } catch (const std::exception &e) {
            reply = {{"ok", false}, {"error", QString::fromUtf8(e.what())}};
        }
        // self is only looked at on the window's thread, where the model is destroyed
        QMetaObject::invokeMethod(QCoreApplication::instance(), [self, token, reply] {
            if (!self) return;
            --self->m_busy;
            emit self->busyChanged();
            const QString created = reply["result"].toMap()["dir"].toString();
            if (reply["ok"].toBool() && !created.isEmpty() && self->m_dir.isEmpty()) self->follow(created);
            emit self->done(token, reply);
        }, Qt::QueuedConnection);
    });
    m_workers << t;
    connect(t, &QThread::finished, this, [this, t] {
        m_workers.removeOne(t);
        t->deleteLater();
    });
    t->start();
    return token;
}
