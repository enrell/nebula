---
name: Deploy
description: Ship a fix that was investigated here, and watch production after it
modes: investigation, code
danger: true
---
Work in this order and do not skip a step. Before each step, say on the live panel (nebula_live) what you are about
to do; after it, mark it with nebula_playbook_step. Stop and ask the examiner when a step needs a decision, a
credential or anything outside the repository.

1. List every change since the last review and check that the examiner marked them reviewed
2. Run the local load test through the proxy and record the run as a measurement in the catalog
3. Open the merge request with a description of what changed and why
4. Wait for the pipeline and report its result
5. Deploy to production the way the repository documents it
6. Watch the production dashboard for one hour and record the success rate as a measurement
