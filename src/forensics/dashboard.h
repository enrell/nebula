#pragma once
#include <QString>

// The case at a glance, as a view document (.neb) that nebula draws next to the panes and redraws whenever the case
// changes: authorization, counts, findings and their review state, the team board, evidence, recent custody entries
// and the integrity of the case (custody chain, state files, stale reviews). Text that agents or targets wrote
// (titles, names, actors, the authorization itself) is only ever put in table cells and titles, which the view draws
// as plain text, never in Markdown.
namespace Fx {

class Case;

QString renderDashboard(const Case &c);
QString dashboardPath(const Case &c);   // <case>/.nebula/dashboard.neb
// Writes the dashboard. Renders land in custody order: a render that another step overtook is drawn again before
// it is written, so the file never goes back to an older state of the case. Throws Error.
void writeDashboard(const Case &c);
// Rewrites the dashboard if it was ever opened (the view reloads when its file changes). Never throws.
void refreshDashboard(const Case &c);

} // namespace Fx
