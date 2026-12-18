#include "settings.h"
#include "paths.h"
#include <QCoreApplication>
#include <QFile>
#include <QJsonDocument>
#include <QMetaProperty>

Settings::Settings(QObject *parent) : QObject(parent) {
    s_instance = this;
    m_saveTimer.setSingleShot(true);
    m_saveTimer.setInterval(300);
    connect(&m_saveTimer, &QTimer::timeout, this, [this] { save(); });
    load();
    connect(this, &Settings::changed, &m_saveTimer, qOverload<>(&QTimer::start));
    connect(this, &Settings::fontChanged, &m_saveTimer, qOverload<>(&QTimer::start));
    // a change made just before quitting (Kill all & quit) must not wait for the timer that will never fire
    if (QCoreApplication::instance())
        connect(QCoreApplication::instance(), &QCoreApplication::aboutToQuit, this, [this] { if (m_saveTimer.isActive()) { m_saveTimer.stop(); save(); } });
}

QString Settings::socketPath() const { return Paths::socket(); }

QString Settings::path() { return Paths::configDir() + "/settings.json"; }

void Settings::setFontFamily(const QString &f) {
    if (f == m_fontFamily) return;
    m_fontFamily = f.trimmed();
    emit fontChanged();
}

void Settings::setFontSize(double s) {
    if (s != 0) s = qBound(6.0, s, 32.0);
    if (qFuzzyCompare(s + 1, m_fontSize + 1)) return;
    m_fontSize = s;
    emit fontChanged();
}

void Settings::setSidebarWidth(int w) {
    w = qBound(140, w, 600);
    if (w == m_sidebarWidth) return;
    m_sidebarWidth = w;
    emit changed();
}

void Settings::setExplorerWidth(int w) {
    w = qBound(160, w, 800);
    if (w == m_explorerWidth) return;
    m_explorerWidth = w;
    emit changed();
}

void Settings::setCasePanelWidth(int w) {
    w = qBound(240, w, 900);
    if (w == m_casePanelWidth) return;
    m_casePanelWidth = w;
    emit changed();
}

void Settings::load() {
    QFile f(path());
    if (!f.open(QIODevice::ReadOnly)) return;
    const QJsonObject o = QJsonDocument::fromJson(f.readAll()).object();
    for (auto it = o.begin(); it != o.end(); ++it) set(it.key(), it.value().toVariant());
}

QJsonObject Settings::toJson() const {
    QJsonObject o;
    const QMetaObject *mo = metaObject();
    for (int i = mo->propertyOffset(); i < mo->propertyCount(); ++i)
        if (mo->property(i).isWritable()) o[QString::fromLatin1(mo->property(i).name())] = QJsonValue::fromVariant(mo->property(i).read(this));
    return o;
}

void Settings::save() const {
    Paths::configDir();
    QDir().mkpath(Paths::configDir());
    QFile f(path());
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) f.write(QJsonDocument(toJson()).toJson(QJsonDocument::Indented));
}

bool Settings::set(const QString &key, const QVariant &value) {
    const QMetaObject *mo = metaObject();
    const int idx = mo->indexOfProperty(key.toLatin1().constData());
    if (idx < mo->propertyOffset()) return false;
    QMetaProperty p = mo->property(idx);
    QVariant v = value;
    if (!v.canConvert(p.metaType()) || !v.convert(p.metaType())) return false;
    if (key == "scrollback") v = qBound(0, v.toInt(), 1000000);
    if (key == "viewPlacement" && !viewPlacements().contains(v.toString())) return false;
    if (key == "restorePrograms" && !restoreModes().contains(v.toString())) return false;
    return p.write(this, v);
}

void Settings::resetAll() {
    setFontFamily({});
    setFontSize(0);
    m_scrollback = 10000;
    m_shell.clear();
    m_copyOnSelect = true;
    m_focusFollowsMouse = false;
    m_notifications = true;
    m_urlClick = true;
    m_sidebarWidth = 236;
    m_explorerOpen = false;
    m_closeToTray = true;
    m_explorerHidden = false;
    m_explorerWidth = 260;
    m_casePanelOpen = false;
    m_casePanelWidth = 340;
    m_aiProfile.clear();
    m_aiModel.clear();
    m_aiSummaries = false;
    m_viewPlacement = "modal";
    m_restorePrograms = "run";
    emit changed();
}
