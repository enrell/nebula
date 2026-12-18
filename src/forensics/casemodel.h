#pragma once
#include "fx.h"
#include <QAbstractListModel>
#include <QFileSystemWatcher>
#include <QList>
#include <QObject>
#include <QTimer>
#include <QVariant>
#include <memory>

class QThread;

// One list of the case (findings, tasks, evidence or custody entries) for a ListView. Each reload hands it the new
// list and it applies only the difference, matched by each item's key (inserted, removed, moved and changed rows),
// so a view keeps its delegates, what is typed in them and its scroll position while agents change the case.
// Delegates see an item as the role "record".
class CaseList : public QAbstractListModel {
    Q_OBJECT
    Q_PROPERTY(int count READ count NOTIFY countChanged)
public:
    enum Role { RecordRole = Qt::UserRole + 1 };
    explicit CaseList(const QString &key, QObject *parent = nullptr);

    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    int count() const { return int(m_items.size()); }
    QVariantList items() const { return m_items; }
    Q_INVOKABLE QVariantMap get(int row) const;
    void update(const QVariantList &items);

signals:
    void countChanged();

private:
    QStringList keysOf(const QVariantList &items) const;
    QString m_key;
    QVariantList m_items;
    QStringList m_keys;
};

// The case panel's view of the case the current space works in: found by walking up from the space's folder, re-read
// whenever an agent changes it, and the panel's actions run through the same dispatcher (and the same checks and
// custody records) as the agents' tools. The person at the window acts as the role "examiner" (or $NEBULA_ROLE).
class CaseModel : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool active READ active NOTIFY dirChanged)
    Q_PROPERTY(QString dir READ dir NOTIFY dirChanged)
    // Why the followed case cannot be read (a newer format, a damaged case.json), "" when it can. The panel shows it
    // in place of the case, whose info and lists are then empty.
    Q_PROPERTY(QString error READ error NOTIFY changed)
    // {id, title, purpose, status, ...} + scope + summary + authorization_problem + team ([{role, pane, agent,
    // harness_agent, session, model, started}] from team.launch)
    Q_PROPERTY(QVariantMap info READ info NOTIFY changed)
    Q_PROPERTY(QVariantList findings READ findings NOTIFY changed)
    Q_PROPERTY(QVariantList tasks READ tasks NOTIFY changed)
    Q_PROPERTY(QVariantList evidence READ evidence NOTIFY changed) // newest first
    // the newest entries, newest first; on a closed case the post-closure journal's (marked after_close: true) come
    // before the custody log's
    Q_PROPERTY(QVariantList custody READ custody NOTIFY changed)
    // The same lists as models for ListViews (rows keyed by id, custody entries by hash)
    Q_PROPERTY(CaseList *findingList READ findingList CONSTANT)
    Q_PROPERTY(CaseList *taskList READ taskList CONSTANT)
    Q_PROPERTY(CaseList *evidenceList READ evidenceList CONSTANT)
    Q_PROPERTY(CaseList *custodyList READ custodyList CONSTANT)
    Q_PROPERTY(QString actor READ actor CONSTANT)                  // who the panel's actions are recorded as
    Q_PROPERTY(QVariantList roles READ roles CONSTANT)
    Q_PROPERTY(int busy READ busy NOTIFY busyChanged)              // actions still running
public:
    explicit CaseModel(Fx::Api api, QObject *parent = nullptr);
    // Actions still running are told that nebula is closing (their calls into the window fail) and waited for, so
    // each one records its outcome and none outlives the model.
    ~CaseModel() override;

    bool active() const { return !m_dir.isEmpty(); }
    QString dir() const { return m_dir; }
    QString error() const { return m_error; }
    QVariantMap info() const { return m_info; }
    QVariantList findings() const { return m_findings.items(); }
    QVariantList tasks() const { return m_tasks.items(); }
    QVariantList evidence() const { return m_evidence.items(); }
    QVariantList custody() const { return m_custody.items(); }
    CaseList *findingList() { return &m_findings; }
    CaseList *taskList() { return &m_tasks; }
    CaseList *evidenceList() { return &m_evidence; }
    CaseList *custodyList() { return &m_custody; }
    QString actor() const { return m_actor; }
    QVariantList roles() const;
    int busy() const { return m_busy; }

    // Follows the case that contains dir (the current space's folder); no case there clears the panel.
    Q_INVOKABLE void follow(const QString &dir);
    Q_INVOKABLE void reload();
    // Runs a forensic method on the followed case (or none, for case.create) off the window's thread; the answer comes
    // back in done(token, {ok, result | error}).
    Q_INVOKABLE int run(const QString &method, const QVariantMap &params);
    // The folder case.create uses for this title when it is given none (Fx::defaultCaseDir).
    Q_INVOKABLE QString defaultCaseDir(const QString &title) const;

signals:
    void changed();
    void dirChanged();   // another case (or none) is followed: what the panel holds for the old one no longer applies
    void busyChanged();
    void done(int token, const QVariantMap &reply);

private slots:
    void close();   // nebula is closing (aboutToQuit): calls into the window fail from now on, nothing new starts

private:
    struct Shared;
    void setDir(const QString &dir);
    void watch();
    QString stamp() const;   // what changes whenever the case does: sizes and times of its files

    std::shared_ptr<Shared> m_shared;   // with the worker threads: whether nebula is closing
    Fx::Api m_api;
    QString m_dir, m_followed, m_error, m_actor;
    QVariantMap m_info;
    CaseList m_findings{"id"}, m_tasks{"id"}, m_evidence{"id"}, m_custody{"hash"};
    QFileSystemWatcher m_watcher;
    QTimer m_debounce;
    QList<QThread *> m_workers;
    int m_busy = 0, m_next = 0;
};
