---
description: Plan or re-plan the case by the method (notes/plan.md and the board)
agent: forensic/lead
---
Plan the case by the method (`.nebula/methodology.md`, phases 1 and 2). Check readiness first with `nebula_case_info`:
if the authorization is not in force, the scope does not cover the question, or the question is not recorded, stop
and ask the human examiner. Then write or update `notes/plan.md` (the question; hypotheses with the evidence that would
support or refute each; sources in order of volatility; roles needed; what done looks like), and put the work on the
board: one `nebula_task_add` per unit of work, with `role`, a `detail` that names the inputs by id, the playbook and
what done looks like, and `depends` for order. Start no active step. Show the plan and the board.
$ARGUMENTS
