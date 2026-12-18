---
description: Verify the integrity of the case and explain every problem
agent: forensic/lead
---
Run `nebula_case_verify`. Explain every problem it reports in plain words (which evidence, artifact or state file,
what no longer matches, what it means for the findings that cite it) and what should happen next; fix nothing by
hand. Then note the custody head (`head` in `nebula_case_custody last=1`; once the case is closed,
`summary.closed.custody_ends_at` in `nebula_case_info`) for the human examiner to keep outside the case.
$ARGUMENTS
