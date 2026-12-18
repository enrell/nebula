#pragma once
#include "fx.h"
#include <QByteArray>
#include <QJsonValue>
#include <QString>
#include <functional>

// The investigation report (report.cpp): report.build writes a nebula view document (.neb: Markdown plus nebula
// components) from the case record, with a machine-readable JSON twin next to it. The methods are declared in fx.h
// (reportMethods); what is here is the escaping and masking every piece of case text goes through, and the file
// writing the report and the dashboard share, exposed for the tests.
namespace Fx::Report {

// Text that comes from the case (titles, summaries, notes, file names) is written by agents and examiners and may
// hold anything, including Markdown, YAML and fence syntax. These make it inert, so it shows as written and can
// never change the structure of the document around it.

// One line of Markdown: whitespace collapsed, every character that starts inline syntax backslash-escaped, and
// line-start syntax (lists, headings, rules) neutralized. Longer than maxChars: cut, with a marker.
QString mdInline(const QString &text, int maxChars = 600);
// Paragraphs of Markdown: line breaks kept (as hard breaks), blank lines kept as paragraph breaks, indentation shown
// without turning into code blocks, and each line escaped like mdInline.
QString mdBlock(const QString &text, int maxChars = 4000);
// One line of plain text (a table cell, not Markdown): cleaned, whitespace collapsed, cut with an ellipsis.
QString clip(const QString &text, int maxChars);
// A double-quoted YAML scalar (JSON string syntax, which YAML reads the same), on one line.
QString yamlString(const QString &text);
// Control characters (except newline and tab) and bidirectional overrides replaced by U+FFFD, CRLF made LF.
QString clean(const QString &text);
// The first n characters of text, never splitting a surrogate pair or one of nebula's masks ("AKIA…(20 chars, fp
// 3f2a9c1b)"): a cut that would fall inside one moves to before it. Every cut in the report goes through this.
QString leftOf(const QString &text, qsizetype n);

// Credentials masked as the custody log masks them (Patterns::redactText, under the case's key), while text that is
// already masked prints as it is: nebula's masks ("AKIA…(20 chars, fp 3f2a9c1b)"), the same written without the
// fingerprint ("LabS…(38 chars)") and one cut short at the end of a text ("AKIA…(20 chars, fp 3f…"), which the custody
// log's length limits produce. Masking one of those again would print a wrong length and a fingerprint of the mask.
QString scrub(const QString &text);
// The same for a record, at any depth, with redactJson's rules for names that say they hold a credential
QJsonValue scrubJson(const QJsonValue &value);
// Text an agent wrote (a finding and its reviews, a timeline entry, the case's title and conclusion, an artifact's
// summary, an annotation, the report's title): it was checked when it was stored, so only the case's register and
// the strict credential formats apply (Patterns::redactWritten), never the rules that mask a value because of where
// it stands. The placeholders agents write ("<masked, fp a6ffe03a>", "token=Zq…(fp f63f1d00)") print as written.
QString scrubWritten(const QString &text);
QJsonValue scrubWrittenJson(const QJsonValue &value);
// Paths as the report and the dashboard print them: the case folder made case-relative ("derived/D-0001/x", "." for
// the folder itself) and a home folder shown as "~" (this user's, and any /home/<name>, /Users/<name> or
// C:\Users\<name>), so a report never names the account it was made on
QString shortPaths(const QString &text, const QString &caseRoot);
QJsonValue shortPathsJson(const QJsonValue &value, const QString &caseRoot);

// --- files: report.build and the dashboard write only where they mean to, never through a link ---------------------
// A file is written under a temporary name next to where it goes, then given its name in one step, so nothing at its
// name is ever half written. report.build and the dashboard do this through a Platform::DirHandle on their folder,
// opened from the case root without following a link, so a folder on the way swapped for a link meanwhile leads
// nothing out of the case; these path-based forms open the folder of the file they are given as it is.

// A symbolic link, or on Windows a junction (a link that dangles included)
bool isLink(const QString &path);
// The first component from root (excluded) down to path that is a link, relative to root; "" when there is none.
// Both absolute, path inside root.
QString linkOnTheWay(const QString &root, const QString &path);
// Makes the folders from root (which exists) down to folder, one at a time, never through a link (DirHandle): a link
// met on the way, made meanwhile or dangling, is refused (Refused) and nothing is made past it. Both absolute, folder
// inside root.
void makeFolders(const QString &root, const QString &folder);
// A temporary name next to path, in its folder: ".<name>.<random>.part", which nothing else uses
QString partName(const QString &path);
// Creates path exclusively and writes data, synced to disk. Nothing that exists is ever opened: a file or a link
// (dangling or not) at path fails the write, so a link planted there is never written through. On failure nothing
// is left at path. Throws Error.
void writeNew(const QString &path, const QByteArray &data);
// Gives the file at from (made by the caller, in the same folder) the name to, only when nothing has that name (a
// link to nowhere counts): a second name made in one step, then the first removed. Never follows or replaces a link
// at to. Throws Error.
void commitNew(const QString &from, const QString &to);
// Gives the file at from (in the same folder) the name to in one step, replacing the file there; a link at to is
// replaced, never followed. Throws Error.
void commitReplace(const QString &from, const QString &to);

// For the tests: called while report.build runs, at "rehashed" (the files were re-hashed, the case is not locked
// yet), "commit" (under the case lock, every check done and the report's folder open, right before the files are
// written) and "placed" (the twin has its name, the .neb not yet). Empty: nothing.
void setTestHook(const std::function<void(const QString &stage)> &hook);

} // namespace Fx::Report
