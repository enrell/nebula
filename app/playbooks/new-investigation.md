---
name: New investigation
description: Start on an app: capture its flow and catalog what it relies on
modes: investigation
---
Catalog as you go (nebula_catalog_put): the catalog is what every agent of this workspace reads, and what the
examiner looks at first.

1. Capture the login and the app's main flow through the proxy
2. Catalog every route in the order the app calls it, with what each one requires
3. Catalog the credentials, cookies and tokens in use, and when they expire
4. Catalog the protections you meet (pinning, root or emulator detection, anti-tamper, request signing)
5. Write the open questions as hypotheses, one per entry
