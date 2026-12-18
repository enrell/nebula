---
description: Review the findings waiting for review, in a reviewer session of its own
agent: forensic/reviewer
subtask: true
---
Review the findings that wait for review (`nebula_finding_list status=draft`, `nebula_finding_list status=needs-work`,
and verified ones marked `review_stale`); only these, if named here: $ARGUMENTS
Lists give one line per finding; read the one you review in full with `nebula_finding_list id=F-003`.
Follow your brief: check integrity with `nebula_case_verify`, reproduce each finding from its steps and evidence, try
to refute it, and record the verdict with `nebula_finding_review`, with notes that name the evidence or derived ids
you checked and how. Put rework on the board for every `needs-work`. Report the verdicts.
