#pragma once
#include <QByteArray>
#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <functional>
#include <memory>

class QLockFile;

// A case on disk. Every investigation lives in one directory:
//
//   case.json        what the case is: id, title, examiner, purpose, status, format
//   scope.json       the authorization (who allowed it, reference, validity) and the targets it covers
//   custody.log      append-only JSON lines, each entry chained to the previous one by SHA-256
//   evidence/E-0001/ an original exactly as acquired (read-only, under its own name) and its record .evidence.json
//                    (hashes, source, method, tool, later acquisitions of the same bytes). The record's name starts
//                    with a dot and safeName() strips leading dots, so no acquired file can ever take its place.
//                    Cases of format 1 keep the record in evidence.json; they are still read.
//   derived/D-0001-<kind>/  what a tool made from evidence, with derived.json (inputs, command, status) and, once
//                    sealed or failed, MANIFEST.sha256: "<sha256>  <path>" for each regular file (what sha256sum -c
//                    reads), and comment lines for what is never read: `# link "<path>" -> "<target>"` for a symbolic
//                    link (its target as stored; links are never followed) and `# special "<path>"` for a FIFO, socket
//                    or device
//   findings.json    findings, each tied to the evidence that supports it, with an independent review
//   tasks.json       the team's task board
//   timeline.json    dated events reconstructed from the evidence
//   notes/ reports/  free notes and generated reports
//   .nebula/         lock, run state, the case's secret key, the agents' role and playbook files
//
// Every change to case.json, scope.json, findings.json, tasks.json and timeline.json is recorded in custody with
// the file's new SHA-256 (details.state_sha256 {file: sha256}); every acquisition and every sealed or failed
// artifact with the SHA-256 of its record (details.record_sha256). verify() checks the files against those entries,
// and the scope checks refuse to work from a scope.json that the custody log does not account for.
//
// What the store's own custody entries say of free text (titles, summaries, notes, patches, rules, reasons, commands,
// sources, file names) has credentials masked (Patterns::redactJson, fingerprints under the case's key); ids, hashes,
// sizes and counts are kept as they are. The state files and records keep what was written.
//
// A step the case's rules stop (a target outside the scope, a path the case does not allow, a review by a finding's
// own writer) throws Refused, which the dispatcher records as "refused"; any other failure throws Error.
//
// The case never reads or writes its own files through a link: a state file, record, log or folder below the case
// root that is a symbolic link (or a junction), dangling ones included, is refused (Refused) before anything is
// written, and read as missing. And it never writes over a state file that changed outside nebula: the change is
// recorded (state.mismatch) and refused until the lead or the examiner adopts it (adoptState).
//
// Several agents work on one case at once, each from its own process: every change takes the case lock. Slow work
// (copying and hashing evidence, hashing an artifact's files) happens before the lock is taken.
namespace Fx {

namespace Patterns {
class KeyScope;
class Register;
} // namespace Patterns

class Case {
public:
    // 2: evidence records in .evidence.json, state and record hashes in custody entries
    static constexpr int kFormat = 2;

    // Creates the case in `dir` (which must not exist or be empty). info: title, examiner, purpose, methodology;
    // scope: see setScope. Two creates of one directory at once: one wins, the other throws.
    static std::shared_ptr<Case> create(const QString &dir, const QJsonObject &info, const QJsonObject &scope, const QString &actor);
    // Exactly the case in dir (case.json and custody.log there): never a folder above it. Throws Error when dir holds
    // no case, and Refused when dir lies inside another case's own folders (evidence/, derived/, notes/, reports/,
    // .nebula/): what a target planted there is that case's content, not a case.
    static std::shared_ptr<Case> open(const QString &dir);
    // The case dir containing dir, walking up, or "". The innermost case wins, except one inside another case's own
    // folders (a case.json a target planted in evidence/ or derived/), which is never chosen: cases never nest
    // (create refuses), so such a folder is content of the case around it.
    static QString locate(const QString &dir);

    QString dir() const { return m_dir; }
    QString path(const QString &rel) const;
    QString id() const;

    QJsonObject info() const;
    // reason (optional) is recorded with the change. Who may change what is the dispatcher's rule (case.update).
    void updateInfo(const QJsonObject &patch, const QString &actor, const QString &reason = {});

    // scope.json:
    // {"authorization": {"authorized_by", "reference", "granted", "expires" ("" = no end), "statement"},
    //  "targets": {"hosts": ["example.com", "*.example.com", "10.0.0.0/24"], "packages": ["com.example.app", "com.example.*"],
    //              "devices": ["serial"], "lab_devices": true},
    //  "rules": ["free text rules of engagement"]}
    // A rule is free text: a string is one rule (lines in it are separate rules), never split at its commas.
    // granted and expires are a date (YYYY-MM-DD: the whole day, in this machine's time zone) or a date and time
    // with its offset (2026-12-17T18:00:00Z, 2026-12-17T15:00:00-03:00); they are compared with the current UTC time.
    // An expires before granted is refused when the scope is set. Packages are Android package names, case-sensitive
    // and kept as given (trimmed): segments of letters, digits and _ that start with a letter, at least two
    // (com.example.app), or a prefix ending in ".*" (com.example.*).
    // scope() is scope.json, or, when scope.json does not match the custody log (edited outside nebula), the scope
    // the custody log recorded last (with credentials in its free text masked): an edit is never read back as the
    // scope, nor carried forward by a change.
    QJsonObject scope() const;
    // A host pattern that covers far more than an engagement names (*, 0.0.0.0/0, ::/0, an IPv4 range wider than /8,
    // an IPv6 range wider than /16, a wildcard over a top-level domain such as *.com or *.com.br) is refused unless
    // scope["broad"] is true; the scope.set entry lists it under broad_hosts.
    void setScope(const QJsonObject &scope, const QString &actor);
    // Changes the scope under the case lock, starting from the scope the custody log records. patch: add_hosts,
    // remove_hosts, add_packages, remove_packages, add_devices, remove_devices (arrays or comma-separated strings),
    // hosts, packages, devices (replace the list), authorized_by, reference, granted, expires, statement (replace the
    // field), lab_devices (bool), rules (replace), add_rules (free text, see above), broad (true: a broad host pattern
    // is meant). Replacements apply first, then additions, then removals. "case" is ignored; any other key throws.
    // Only the lead and the examiner change the scope; the authorization fields only the examiner, or the lead with
    // the examiner's approval (approved: the harness says the call carries it). Anyone else is refused (Refused).
    void patchScope(const QJsonObject &patch, const QString &actor, bool approved = false);
    // Empty when the authorization is complete and in force (granted no later than now, not expired), scope.json
    // matches the custody log and the case is open; else why not. Unreadable stored dates count as a problem.
    QString authorizationProblem() const;

    // The host a URL, "host:port", "[v6]:port", "host/path" or bare host names, lowercase (IDN in its xn-- form),
    // without brackets for IPv6. "" for anything that parsers could read differently: user info ('@' before the
    // end of the authority), backslashes, whitespace or control characters anywhere, '%' or non-ASCII in the
    // authority, '?' or '#' right after a host without a scheme, IPv4 in any form but dotted decimal, an invalid
    // port, or anything QUrl does not parse to the same host.
    static QString normalizedHost(const QString &hostOrUrl);
    // normalizedHost() matched against the scope's hosts. A scope pattern given as itself ("*.example.com",
    // "10.0.0.0/24") is in scope, and so is a wildcard inside a scope wildcard ("*.a.example.com" in "*.example.com").
    // false whenever scope.json does not match the custody log.
    bool hostInScope(const QString &hostOrUrl) const;
    // Exactly as given: a name that is not an Android package name is never in scope, and com.Example.app is not
    // com.example.app
    bool packageInScope(const QString &package) const;
    // Listed serials, and local emulators (emulator-<port> exactly, never a host:port) while lab_devices is true
    bool deviceInScope(const QString &serial) const;
    // Throw Refused, naming the target (never how to widen the scope: that is the lead's call). requireHost returns
    // the normalized host it checked (callers may ignore it).
    QString requireHost(const QString &hostOrUrl) const;
    // An http:// or https:// URL whose host is in scope, parsed and normalized: the URL adapters must hand to tools
    // instead of the string they were given. Lowercase scheme and host, no user info (refused), and no fragment (it
    // is dropped: it never reaches the server). Other schemes are refused.
    QUrl requireUrl(const QString &url) const;
    void requirePackage(const QString &package) const;
    void requireDevice(const QString &serial) const;

    // Evidence. The original is copied in, hashed (SHA-256, SHA-1, MD5) and made read-only, and never changes again.
    // meta: source (where it came from), method (how: copy, adb pull, http get, proxy capture, ...), tool,
    // tool_version, description, acquired_from (device / host), parent (an evidence id). Returns the record.
    // The same bytes acquired again keep one original: the new acquisition (its meta, when and by whom) is added
    // to the existing record's "acquisitions" list, and the record comes back with "duplicate": true.
    QJsonObject addEvidenceFile(const QString &src, const QJsonObject &meta, const QString &actor);
    QJsonObject addEvidenceData(const QByteArray &data, const QString &fileName, const QJsonObject &meta, const QString &actor);
    QJsonArray evidence() const;
    QJsonObject evidenceItem(const QString &id) const;   // exactly E-<digits>; throws
    QString evidenceFile(const QString &id) const;       // absolute path of the original; throws
    // An evidence id, or a path (relative ones against baseDir, else the process's working directory):
    // - a path to an original in evidence/ resolves to its id;
    // - a path inside derived/D-0001-<kind>/ is acquired with source "derived D-0001: <path inside it>", method
    //   "copy from a derived artifact" and parent = the artifact's first evidence input, so the chain from the
    //   original stays visible;
    // - refused (Refused): paths under .nebula/, anything in evidence/ that is not an original (records included),
    //   an artifact's own derived.json and MANIFEST.sha256, and a path inside the case that a link leads outside it;
    // - any other file is acquired with meta.
    // Returns the evidence id.
    QString resolveEvidence(const QString &idOrPath, const QJsonObject &meta, const QString &actor, const QString &baseDir = {});

    // Derived artifacts. beginDerived makes derived/D-0001-<kind>/ for a tool to write into (meta, such as inputs,
    // tool and command, is recorded right away, so a pane that writes into it can be sealed later); sealDerived
    // records its inputs, command and a manifest of every file in it (with SHA-256), so verify notices later changes.
    // Symbolic links in it are recorded as links with their target ("links": how many), never followed: a link
    // added, removed or pointed elsewhere after the seal is a change. An artifact is sealed once: a second seal (or a
    // seal after failDerived) throws. A folder that is not one of this case's artifact folders (or is a link) is
    // refused.
    // Returns the absolute directory. Records derived.begun (its lineage: inputs, kind, tool, tool_version, command,
    // created, begun_by, and the begin record's SHA-256) under meta["begun_by"], else the caller (setCaller): the seal
    // takes the lineage from that entry, so a tool that rewrites derived.json in its folder cannot change where the
    // artifact says it comes from (the seal names what it put back in "record_edited").
    QString beginDerived(const QString &kind, const QJsonObject &meta = {});
    QJsonObject sealDerived(const QString &dir, const QJsonObject &meta, const QString &actor);   // meta: kind, inputs[], tool, tool_version, command, summary
    // Closes an open artifact whose tool failed: status "failed", "failed": true, "reason": why, and the same
    // manifest as a seal over what is there (a failed attempt stays part of the record). Throws unless it is open.
    void failDerived(const QString &dir, const QString &why, const QJsonObject &meta, const QString &actor);
    // Removes an open artifact (a step that never ran) and records that, with a manifest of what was in it. Refuses
    // sealed and failed ones. Its id is not given out again.
    void discardDerived(const QString &dir, const QString &actor);
    QJsonArray derived() const;
    QJsonObject derivedItem(const QString &id) const;   // exactly D-<digits>; throws. With "annotations" when it has any
    // Appends a correction or an annotation to a sealed or failed artifact without touching it: kept in the custody
    // log (derived.annotated, text masked of credentials) and shown with the artifact as "annotations". kind:
    // correction | annotation.
    QJsonObject annotateDerived(const QString &id, const QString &kind, const QString &text, const QString &actor);
    QString derivedDir(const QString &id) const;        // throws
    // The newest sealed derived artifact of `kind` made from `input` (an evidence or derived id; "" for any), or {}.
    // Open and failed artifacts (status "failed", or sealed with "failed": true) are skipped. With matches, only
    // artifacts it accepts (its record, derived.json) count: one made with the same options, for example.
    QJsonObject latestDerived(const QString &kind, const QString &input) const;
    QJsonObject latestDerived(const QString &kind, const QString &input, const std::function<bool(const QJsonObject &)> &matches) const;

    // The custody log. Every entry: seq, time (UTC), actor, action, details, prev, hash. log() records something
    // that already happened, so it waits for the case lock as long as it takes instead of giving up after 20 s.
    // An append never restarts the chain: a log whose last line is incomplete or damaged refuses appends until
    // repairCustody(). A failed append is cut back off the file.
    QJsonObject log(const QString &actor, const QString &action, const QJsonObject &details);
    QJsonArray custody(int last = 0) const;
    QString custodyHead() const;   // hash of the last entry

    // A closed case's custody log ends at the entry that closed it, so the head quoted at the close stays the head of
    // the record handed over. What still happens on a closed case (case.verify, report.build, activity.record,
    // refused attempts) goes to its post-closure journal (kAfterCloseFile) instead: entries in the custody log's form
    // (seq counted from 1), each with closed_seq, the closing entry's seq, and chained from that entry's hash, so the
    // journal hangs off the closed record and cannot be passed off as part of it. Reopening seals it into the log: the
    // reopening entry records its entries and SHA-256 (details.after_close: {file, entries, sha256, closed_seq}) and
    // the file is kept as .nebula/after-close-<closed_seq>.log; verify() checks both kinds. The entries of a call
    // that started while the case was open, and those of stopping what still runs (a capture sealed after the close
    // changes the record), go to the custody log all the same (RecordAfterClose).
    static const QString kAfterCloseFile;
    // where a harness keeps tool results too large for it to carry (the opencode plugin), each recorded as
    // activity.record kind=result with its path and SHA-256: case.verify and the report check them
    static const QString kResultsDir;
    QJsonArray afterClose(int last = 0) const;   // the current journal ([] while the case is open)
    class RecordAfterClose {
    public:
        explicit RecordAfterClose(Case &c) : m_case(c), m_previous(c.m_recordAfterClose) { c.m_recordAfterClose = true; }
        ~RecordAfterClose() { m_case.m_recordAfterClose = m_previous; }
        RecordAfterClose(const RecordAfterClose &) = delete;
        RecordAfterClose &operator=(const RecordAfterClose &) = delete;

    private:
        Case &m_case;
        bool m_previous;
    };
    // A handover of an original (from, to, reason, method): its hash is checked again first, and a changed original is
    // refused (Refused). Recorded as evidence.transferred; the record itself never changes.
    QJsonObject transferEvidence(const QString &id, const QJsonObject &handover, const QString &actor);
    // Moves a damaged tail (an interrupted write: an incomplete last line, or lines that are not entries) into
    // .nebula/custody-damaged-<time>.bin, cuts the log back to its last whole entry and records custody.repaired
    // with the removed bytes' size and SHA-256. Returns {repaired, removed_bytes, removed_sha256, saved_to}.
    QJsonObject repairCustody(const QString &actor);
    // {ok,
    //  chain: {ok, entries, head, problem, broken_at, expected_head_found},
    //  evidence: [{id, ok, problem}],   every evidence folder and every acquisition in the log: the record's name,
    //            sha256 and size against the evidence.acquired entry, the record's bytes against the last
    //            record_sha256 logged for it, the original's hash against the logged sha256, no other files; a folder,
    //            record or original that is a link is reported, not followed
    //  derived: [{id, ok, problem | note}],   sealed and failed artifacts against their custody entry (status,
    //            manifest_sha256, record_sha256) and their files and links against the manifest; discarded ones must
    //            be gone. Links are compared by their target, never followed: nothing outside the case is read
    //  state: [{file, ok, problem | note}],   case.json, scope.json, findings.json, tasks.json, timeline.json against
    //            the SHA-256 their last custody entry recorded (scope.json of older cases: against the last scope.set)
    //  findings: [{id, ok, problem}],   verified findings whose content or cited items changed after the review
    //  problems: [string],   every problem above, one line each ("derived D-0002: ...")
    //  unfinished: [{seq, method, actor, time}],   active steps whose "started" entry (details.outcome "started") no
    //            later entry names in details.started_seq: still running, or killed before they could record how they
    //            ended. They do not make ok false
    //  notes: [string],   leftovers of interrupted acquisitions, folders of the case that are links, and the like
    //  kit_drift: [{file, problem: changed | missing | link, recorded_sha256, found_sha256 (changed), installed_seq,
    //            security, detail (link)}],   the kit files against the SHA-256 the last kit.installed entry that wrote
    //            each recorded; security: a file that sets what the agents may do or which code their harness runs
    //            (opencode.jsonc, the case plugin, the agent definitions, the MCP configurations, the method list).
    //            They do not make ok false: the kit is how the agents were set up, not part of the record ok vouches
    //            for, and the examiner may change it on purpose; each one is in warnings
    //  warnings: [string],   what the examiner should look at that is no problem of the record (kit drift)
    //  checked, hashed_files}
    // The custody log, the state files, the evidence and artifact records, the case's folders and the kit are read
    // under the case lock (waiting for it as long as it takes), so a step recorded meanwhile is wholly in the check or
    // wholly out of it; the originals and the artifacts' files are re-hashed after it is released. A case whose lock
    // cannot be taken (read-only media) is checked without it, and notes say so.
    // Only the verified part of the chain is used for the cross-checks. Custody lines must be in the exact form
    // nebula writes (an edited line that still parses to the same entry is reported). expectHead: a head kept
    // outside the case; the chain must contain it (a truncated or rewritten log does not). With hashFiles false the
    // artifacts' files are still listed against their manifests (added, removed, a link pointed elsewhere).
    QJsonObject verify(bool hashFiles = true, const QString &expectHead = {}) const;

    // Findings: {title, summary, severity (info|low|medium|high|critical), category (e.g. WSTG-ATHN-04, MASVS-NETWORK-1),
    // evidence: [ids], steps: [reproduction, free text: a string is one step, lines in it are steps], confidence
    // (unstated|low|medium|high; unstated when not given), hypothesis, impact, recommendation}.
    // A finding starts as draft. Its "editors" are its author and everyone whose update changed its content; none of
    // them can review it, and neither can a call from the pane of any of them (pane: the caller's nebula pane, "" when
    // unknown), from the harness session of any of them, or from a session one of those sessions started (session,
    // parentSession: what the agent's harness says, "" when unknown): those reviews, and a verdict set through
    // updateFinding, are refused (Refused). A withdrawn finding is set back to draft before it is reviewed. A finding
    // whose content changes after a verdict (verified, refuted, needs-work) is a draft again. verified needs evidence
    // references, and every cited derived artifact sealed. Reviews are never removed: a later one supersedes. A review
    // records the finding's content hash and the sha256 / manifest_sha256 of what it cites; findings() marks a
    // verified finding whose content or cited items changed since with "review_stale": true and "review_stale_reason".
    // Actors are compared after normalizeActor(). Who may review, and what notes say, is the dispatcher's rule
    // (finding.review).
    QJsonObject addFinding(const QJsonObject &f, const QString &actor, const QString &pane = {}, const QString &session = {});
    QJsonObject updateFinding(const QString &id, const QJsonObject &patch, const QString &actor, const QString &pane = {},
                              const QString &session = {});
    QJsonObject reviewFinding(const QString &id, const QString &verdict, const QString &notes, const QString &actor, const QString &pane = {},
                              const QString &session = {}, const QString &parentSession = {});   // verified|refuted|needs-work
    QJsonArray findings() const;
    // How actors are compared and recorded: trimmed and lowercase ("Web " is "web").
    static QString normalizeActor(const QString &actor);

    // Task board: {title, role, detail, depends: [ids], findings: [F-ids]}; status open|claimed|blocked|done|dropped,
    // result. A task for the reviewer that lists findings is a review task: reviewFinding marks each finding it names in
    // every such task that is not done or dropped (reviewed: [{id, verdict}]), whoever holds it, and finishes the task
    // (done, done_by the reviewer, result "F-003 verified, F-004 needs-work") once every finding it lists has a verdict,
    // recorded as task.updated (reviewed_by: the finding). The reviewer keeps no other books. A dropped
    // task says why (reason). updateTask refuses (Refused) any change to a task someone else holds (claimed, or
    // blocked: whoever blocks a task holds it), and (Error) claiming or finishing one whose dependencies are not done,
    // unless the patch holds "force": true, which only the lead and the examiner may give (Refused for anyone else; a
    // takeover is recorded with whom it was taken from). A task set back to open is nobody's.
    QJsonObject addTask(const QJsonObject &t, const QString &actor);
    QJsonObject updateTask(const QString &id, const QJsonObject &patch, const QString &actor);
    QJsonArray tasks() const;

    // Timeline events: {time (ISO 8601 date and time with its offset: Z or +hh:mm), description,
    // source (evidence/derived ids: one, a list, or comma-separated; kept as "E-0001, E-0002"), kind}. A time without
    // an offset, or a date alone, is refused.
    QJsonObject addEvent(const QJsonObject &e, const QString &actor);
    QJsonArray timeline() const;   // sorted by time

    // Small run state shared between calls (the proxy's pane, a running emulator): .nebula/state.json
    QJsonObject state() const;
    void setState(const QString &key, const QJsonValue &value);

    // A state file (case.json, scope.json, findings.json, tasks.json, timeline.json) that changed outside nebula, taken
    // into the record on the word of the lead or the examiner (the dispatcher checks who): a copy of the file as found
    // goes to .nebula/adopted/, and state.adopted records the hash the log had and the one found. scope.json is never
    // taken as found: the scope the custody log recorded is written back (scope changes go through patchScope).
    // Returns {file, recorded_sha256, found_sha256, kept, restored}. Throws when the file matches its record.
    QJsonObject adoptState(const QString &file, const QString &reason, const QString &actor);

    // Writes a file of the case's own that is no state file (a dashboard, a kit file) atomically. Refused (Refused)
    // when it, or a folder below the case root on its way, is a link: the case never writes through one.
    void writeOwnFile(const QString &rel, const QByteArray &bytes) const;
    // The first path below the case root on the way to rel (rel itself included) that is a link, or "".
    QString linkOnPath(const QString &rel) const;

    // 32 random bytes kept in .nebula/secret.key (owner-only), made on first use: the key for fingerprints of
    // secrets that must be comparable within the case without being guessable from the custody log.
    QByteArray secretKey() const;

    // While it lives, the Patterns functions on this thread mask with the case's key and its register of masked values
    // (.nebula/register, owner-only, append-only: fingerprints and lengths, never values; see Patterns::Register).
    // Fingerprints agree with the case's other records, every credential masked is added to the register, and every
    // value in it is masked wherever it appears. The outermost one reads the register again (other agents add to it);
    // what was added is appended when one ends and before every custody entry. A case that cannot hold its key masks
    // under this process's key, without a register. One thread; nests.
    class Redaction {
    public:
        explicit Redaction(const Case &c);
        ~Redaction();
        Redaction(const Redaction &) = delete;
        Redaction &operator=(const Redaction &) = delete;

        struct Shared;   // the case's register and how deep the scopes on it are nested

    private:
        // not the Case: a call may open another case in its place (case.create, case.open) while this one lives
        std::shared_ptr<Shared> m_shared;
        QString m_dir;
        std::unique_ptr<Patterns::KeyScope> m_keys;
    };

    // The rule of engagement that lets the team use a credential found in evidence, which web.acquire refuses to send
    // otherwise: a rule that starts with these words (letter case and spacing aside), followed by nothing or by its
    // limits ("Credentials found in evidence may be used: the staging admin token, for read-only requests"). Adding
    // it is a change to the authorization: the examiner's, or the lead's with the examiner's approval.
    static const QString kFoundCredentialsRule;
    // Whether the scope's rules hold kFoundCredentialsRule
    bool allowsFoundCredentials() const;
    static bool isFoundCredentialsRule(const QString &rule);
    // The rule of engagement that lets the team request leads: addresses the case has not observed the client request
    // or link (a path in robots.txt, a comment, a string in code; see Web::refuseLead), which web.acquire and
    // proxy.browser refuse otherwise. Words and gate as kFoundCredentialsRule ("Leads may be requested: the paths in
    // robots.txt, GET only").
    static const QString kLeadsRule;
    bool allowsLeads() const;
    static bool isLeadsRule(const QString &rule);

    // The bytes of a file of a sealed artifact (rel: its path in the artifact's folder), read only while the artifact
    // is as its seal recorded it: its derived.json hashes to the record_sha256 and its MANIFEST.sha256 to the
    // manifest_sha256 of the derived.sealed custody entry, and the file to its line in the manifest, with no link on the
    // way. Throws Error naming what differs. For decisions made from an artifact's content (what the client was seen
    // requesting), which a tool or an agent with a shell could otherwise edit.
    QByteArray sealedFile(const QString &id, const QString &rel, qint64 max) const;

    // Where values of the case's register (Patterns::Register: the credentials found in evidence; all: those callers
    // gave too) appear in clear in what the team writes and what is recorded, by fingerprint and place, never the
    // value: the state files (by field), notes/, work/, reports/, every derived artifact's derived.json and the files of
    // the artifacts begun by hand (derived.begin), the custody log and the post-closure journals. Evidence and what
    // tools made from it hold such values by nature and are not read. Needs the case's Redaction in force (the
    // dispatcher's). {register: {values, found, prefixes}, places: [{file, field | line, seq, fp, length, match: value |
    // prefix, found}], places_total, truncated, values: [{fp, length, found, places}], clean, checked: {files, bytes},
    // skipped: [{file, why}], note}
    QJsonObject secretPlaces(bool all) const;

    // Counts for dashboards: evidence, derived, findings by status and severity, tasks by status, custody entries.
    QJsonObject summary() const;

    // Who entries that take no actor are made for (derived.begun of an artifact a tool adapter opens): the dispatcher
    // sets the caller's actor. "examiner" when nobody set it.
    void setCaller(const QString &actor);

    // Runs fn holding the case lock (across processes). Reentrant within one process. Gives up after 20 s.
    void locked(const std::function<void()> &fn) const;

private:
    struct Index;

    explicit Case(const QString &dir);
    int format() const;
    QJsonObject readJson(const QString &rel) const;
    void writeJson(const QString &rel, const QJsonObject &o) const;   // atomic (QSaveFile)
    // Writes a state file and records the change with its new SHA-256; puts the file back when the entry cannot be
    // appended, so no change exists without its custody line.
    QJsonObject commitState(const QString &rel, const QJsonObject &doc, const QString &actor, const QString &action, QJsonObject details);
    QString nextId(const QString &prefix, int width, const QStringList &taken) const;
    QJsonObject logUnlocked(const QString &actor, const QString &action, const QJsonObject &details);
    QJsonObject appendAfterClose(const QString &actor, const QString &action, const QJsonObject &details);   // see kAfterCloseFile
    QJsonObject appendCustody(const QString &actor, const QString &action, const QJsonObject &details);
    // Throws Refused when the case is closed (and no RecordAfterClose is in force): nothing changes a closed record
    void refuseWhenClosed(const QString &what) const;
    // an open artifact's record with who began it (and in which session) as derived.begun recorded it
    QJsonObject asBegun(QJsonObject rec, const QJsonObject &begun) const;
    void lockAndRun(const std::function<void()> &fn, bool patient) const;
    QJsonObject storeEvidence(const std::function<QString(const QString &file)> &write, const QString &fileName, const QJsonObject &meta, const QString &actor);
    QString recordPath(const QString &eid) const;   // the record of an evidence folder: .evidence.json, or evidence.json in format 1
    QString derivedIdOfDir(const QString &dir, QString *clean) const;   // throws unless dir is one of this case's artifacts
    QJsonObject closeDerived(const QString &dir, const QJsonObject &meta, const QString &actor, const QString &status, const QString &why);
    void setScopeUnlocked(const QJsonObject &scope, const QString &actor, bool broad);
    Index index() const;                     // what the custody log recorded last for each state file (cached)
    QString scopeProblem() const;           // "" when scope.json matches the custody log
    QString staleReview(const QJsonObject &finding) const;
    QJsonArray markReviewTasks(const QString &findingId, const QString &verdict, const QString &actor);   // under the lock
    QStringList taskFindings(const QJsonValue &v) const;   // the finding ids a task lists, checked
    void keepRegister() const noexcept;   // appends the register's new entries to .nebula/register

    QString m_dir;
    mutable int m_format = 0;
    mutable int m_lockDepth = 0;
    mutable std::shared_ptr<QLockFile> m_lock;
    mutable std::shared_ptr<Index> m_index;
    mutable std::shared_ptr<Redaction::Shared> m_redaction;   // see Redaction
    QString m_caller;   // see setCaller
    bool m_recordAfterClose = false;   // see RecordAfterClose
};

// Hashes of a file: {"sha256", "sha1", "md5", "size"}. Throws Error when it cannot be read.
QJsonObject hashFile(const QString &path);
QString sha256Hex(const QByteArray &data);
QString nowUtc();   // ISO 8601 with milliseconds, UTC
// A file name made safe for the case folders: no separators or control characters, and no leading or trailing dots
// and spaces in any order (" .evidence.json" is "evidence.json"), so no name is ever a dot-file like a record.
QString safeName(const QString &name);

} // namespace Fx
