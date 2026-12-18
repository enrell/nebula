#pragma once
#include "forensics/fx.h"
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <functional>

// The tool surface of the MCP bridge (used by external agents).
// Every tool is a thin wrapper over the nebula automation API, reached through an injected `Api` callable.
namespace Tools {

using Api = std::function<QJsonValue(const QString &method, const QJsonObject &params)>;

struct ToolError { QString msg; };

// Who called a tool. Normally the agent that started this MCP server: its pane is this process's NEBULA_PANE. A
// shared opencode service serves every opencode pane from one server process started with the environment of
// whichever client came first, so its environment says nothing about the caller; it names the caller's session in
// params._meta["ai.opencode/sessionID"] instead, and nebula is asked which pane runs that session (pane.find).
class Caller {
public:
    static Caller fromEnvironment();
    // `meta` is the tools/call params._meta; without the harness's key this is fromEnvironment()
    static Caller fromMeta(const QJsonObject &meta, Api api);

    bool fromHarness() const { return m_fromHarness; }   // the harness named the caller: ignore this process's NEBULA_*
    QString harness() const { return m_harness; }         // "opencode"
    QString session() const { return m_session; }         // the harness's session id (ses_...)
    int pane() const;                                     // the caller's pane; -1 when it is not in one nebula knows

private:
    bool m_fromHarness = false;
    QString m_harness, m_session;
    Api m_api;
    mutable int m_pane = -1;
    mutable bool m_resolved = true;
};

struct Spec {
    QString name, description;
    QJsonObject schema;
    bool mutating = false;      // changes the workspace or talks to a pane
    bool destructive = false;   // destructive: needs explicit approval before running
    bool mcpOnly = false;       // blocking / environment-specific, not offered to every client
    std::function<QString(const QJsonObject &args, const Api &api, const Caller &caller)> run;
    // MCP content blocks (e.g. an image) for tools whose result is not only text; the MCP bridge prefers it to run
    std::function<QJsonArray(const QJsonObject &args, const Api &api, const Caller &caller)> content;
};

const QList<Spec> &all();
const Spec *find(const QString &name);
// The forensic context of a tool call by `caller`: this process's environment, or, when the harness named the caller,
// actor "agent:pane-N" (the pane that runs its session) or "agent:opencode", with harness and session set and the
// environment's case, role and harness fields ignored.
Fx::Ctx forensicContext(const Api &api, const Caller &caller);
// One MCP tools/call: the result object, {content: [...]} or {content: [text], isError: true} when the tool failed
// (a refused forensic step says "refused"). `meta` is params._meta, which may name the caller (see Caller).
QJsonObject call(const Spec &tool, const QJsonObject &args, const QJsonObject &meta, const Api &api);
bool needsApproval(const Spec &s, const QJsonObject &args);   // destructive tools and dangerous run_action values
QString pretty(const QJsonValue &v);

} // namespace Tools
