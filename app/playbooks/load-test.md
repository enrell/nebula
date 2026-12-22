---
name: Load test
description: Measure a fix locally, through the proxy, before it reaches production
modes: investigation
---
Record the run in the case catalog (kind measurement) with its summary and the points of each series, so the Tests
screen can draw it. Keep the parameters of the previous run unless the examiner says otherwise.

1. Check that the proxy is running and clear the previous capture
2. Read the previous measurement in the catalog and reuse its parameters
3. Run the load test and keep the raw results in a file of the workspace
4. Record success rate and latency (p50, p95) over time as a measurement
5. Compare with the previous run and update the hypotheses it confirms or rejects
