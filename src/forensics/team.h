#pragma once
#include <QJsonArray>
#include <QString>

// The investigation team: the roles agents play in a case, and the files that teach them (team.cpp).
namespace Fx {

class Case;

// Writes the case kit into a case: AGENTS.md and CLAUDE.md (how to work this case), the role briefs in .nebula/roles/,
// the playbooks in .nebula/playbooks/, Claude Code subagents in .claude/agents/, the MCP config files that give
// Claude, Codex and Gemini the nebula tools (.mcp.json, .gemini/settings.json), and opencode's part: opencode.jsonc
// (the lead as default agent, the global nebula MCP server off in the case, policies that keep every MCP server and
// every plugin but the case's out of opencode in the case, the project permissions), the case plugin
// (.opencode/plugins/nebula.js, with the nebula-fx command baked in), one agent per role with exactly its tools
// (.opencode/agents/forensic/<role>.md), the playbooks as skills, the /case/... commands and the method list the
// plugin falls back on (.nebula/opencode/methods.json). Existing files are kept; nothing is written through a link (a
// link at a kit file is replaced, one on the way to it refused); nebula's opencode 1 config (opencode.json, exactly its
// shape) is removed. Records what it wrote, with hashes, in kit.installed. Returns ancestorInstructions(case dir), and
// warnings when opencode in the case may get the user's MCP servers or plugins: a kept opencode.jsonc without the
// policies, or what the case plugin last reported it could not keep out (activity.record kind=isolation).
QStringList installCaseKit(Case &c, const QString &actor);

// One warning per instruction file (AGENTS.md, CLAUDE.md) in the folders above a case: agents started in the case
// would load it. Empty when there is none.
QStringList ancestorInstructions(const QString &caseDir);

// {name, title, summary} for every role
QJsonArray roleList();

} // namespace Fx
