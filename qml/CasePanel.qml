import QtQuick

// The case panel: the investigation the current space works in (the case folder it is in, or one above it). It shows
// the authorization and scope, the team and its board, the findings and their review state, the evidence and the
// custody log, re-read whenever an agent changes the case. Its actions go through the same checks and the same
// custody records as the agents' tools; the person at the window acts as the examiner.
//
// Everything a case holds was written by agents, and some of it comes from the targets they examine (page titles,
// file names): every Text here is PlainText, so none of it is read as markup (an <img> in a finding title would make
// this window fetch it).
FocusScope {
    id: root
    readonly property int fs: Math.round(theme.fontSize * 1.33)
    property string section: "findings"     // findings | board | evidence | activity
    property string message: ""
    property bool messageError: false
    property var pending: ({})              // action token -> what to do with its result
    property bool creating: false
    // the review being written: which finding, in which case, the verdict and the notes typed so far (kept here, not
    // in the list's delegate, so a reload of the list never loses them)
    property string reviewing: ""
    property string reviewingDir: ""
    property string verdict: ""
    property string reviewNotes: ""
    readonly property var info: forensics.info
    // the case was read: what the panel shows of it is the case's, not a default
    readonly property bool known: forensics.active && forensics.error === "" && !!info.id
    readonly property var summary: info.summary || ({})
    readonly property var targets: info.scope ? (info.scope.targets || ({})) : ({})
    readonly property var auth: info.scope ? (info.scope.authorization || ({})) : ({})
    // a closed case refuses every change but reopening it, the report and verification: the panel offers none
    readonly property bool closed: info.status === "closed"
    readonly property var team: info.team || []

    function follow() { forensics.follow(app.spaceDir()) }
    function act(method, params, then) {
        const t = forensics.run(method, params || {})
        pending[t] = then || null
        message = method.replace(".", " ") + "…"
        messageError = false
    }
    function say(text) { message = text; messageError = false }
    function severityColor(s) {
        return s === "critical" || s === "high" ? theme.red : s === "medium" ? theme.yellow : s === "low" ? theme.blue : theme.muted
    }
    function statusColor(s) {
        return s === "verified" || s === "done" ? theme.green : s === "refuted" || s === "blocked" ? theme.red
             : s === "needs-work" || s === "claimed" ? theme.yellow : theme.muted
    }
    function problems(r) {
        const out = []
        if (r.chain && !r.chain.ok) out.push("custody: " + r.chain.problem)
        for (const k of ["state", "findings", "evidence", "derived"])
            for (const e of (r[k] || [])) if (e.ok === false) out.push((e.id || e.file) + ": " + e.problem)
        if (r.custody_error) out.push(r.custody_error)
        return out.length ? out.join("; ") : JSON.stringify(r)
    }
    function size(n) {
        return n >= 1048576 ? (n / 1048576).toFixed(1) + " MB" : n >= 1024 ? (n / 1024).toFixed(1) + " KB" : n + " B"
    }
    function create() {
        // the folder shown is the folder used, even if the date turns while the form is open
        const dir = fDir.value.trim() !== "" ? fDir.value.trim() : fDir.placeholder
        const p = { title: fTitle.value.trim(), authorized_by: fBy.value.trim(), reference: fRef.value.trim(), dir: dir }
        if (fHosts.value.trim() !== "") p.hosts = fHosts.value.trim()
        if (fPackages.value.trim() !== "") p.packages = fPackages.value.trim()
        if (fDevices.value.trim() !== "") p.devices = fDevices.value.trim()
        if (fPurpose.value.trim() !== "") p.purpose = fPurpose.value.trim()
        act("case.create", p, (r) => { root.creating = false; root.say("Case " + r.case + " created in " + r.dir) })
    }
    function startReview(id, verdict) {
        root.reviewNotes = ""
        root.reviewing = id
        root.reviewingDir = forensics.dir
        root.verdict = verdict
    }
    function endReview() {
        root.reviewing = ""
        root.reviewingDir = ""
        root.verdict = ""
        root.reviewNotes = ""
    }
    function review(id, verdict, notes) {
        // a review belongs to the case it was opened in: finding ids repeat across cases
        if (root.reviewingDir !== forensics.dir) { endReview(); return }
        act("finding.review", { id: id, verdict: verdict, notes: notes }, () => { root.endReview(); root.say(id + ": " + verdict) })
    }

    Connections {
        target: forensics
        function onDone(token, reply) {
            const then = root.pending[token]
            delete root.pending[token]
            if (!reply.ok) { root.message = reply.error; root.messageError = true; return }
            root.message = ""
            if (then) then(reply.result)
        }
        // another case: nothing begun for the old one carries over
        function onDirChanged() {
            root.endReview()
            root.creating = false
        }
    }
    // the case follows the space, like the explorer's project
    Timer { id: followTimer; interval: 300; onTriggered: root.follow() }
    Connections {
        target: app
        function onCurrentChanged() { followTimer.restart() }
        function onSpacesChanged() { followTimer.restart() }
    }
    Component.onCompleted: follow()

    Rectangle { anchors.fill: parent; color: theme.bg }

    component Label: Text {
        color: theme.muted
        textFormat: Text.PlainText
        font.family: theme.fontFamily; font.pixelSize: root.fs - 3
        elide: Text.ElideRight
    }
    component Value: Text {
        color: theme.fg
        textFormat: Text.PlainText
        font.family: theme.fontFamily; font.pixelSize: root.fs - 1
        elide: Text.ElideRight
    }
    component Small: Button {
        height: root.fs + 8
    }
    component Stat: Column {
        property string label
        property var value
        property color tone: theme.fg
        width: (body.width - 18) / 4
        Text { text: String(parent.value); textFormat: Text.PlainText; color: parent.tone; font.family: theme.fontFamily; font.pixelSize: root.fs + 3; font.bold: true }
        Label { text: parent.label; width: parent.width }
    }
    // a badge for text from the case (a status, a role)
    component Tag: Rectangle {
        property string text
        property color tone: theme.muted
        implicitWidth: tagText.implicitWidth + 14
        implicitHeight: root.fs + 6
        radius: height / 2
        color: Qt.rgba(tone.r, tone.g, tone.b, 0.16)
        border.width: 1
        border.color: Qt.rgba(tone.r, tone.g, tone.b, 0.45)
        Text {
            id: tagText
            anchors.centerIn: parent
            text: parent.text
            textFormat: Text.PlainText
            color: parent.tone
            font.family: theme.fontFamily; font.pixelSize: root.fs - 2; font.bold: true
        }
    }

    // ── header ──
    Item {
        id: header
        anchors { left: parent.left; right: parent.right; top: parent.top }
        height: root.fs + 18
        Text {
            anchors { left: parent.left; leftMargin: 12; right: tools.left; rightMargin: 6; verticalCenter: parent.verticalCenter }
            text: forensics.active ? (root.info.id || "") : "Case"
            textFormat: Text.PlainText
            elide: Text.ElideRight
            color: theme.fg; font.bold: true
            font.family: theme.fontFamily; font.pixelSize: root.fs - 1
        }
        Row {
            id: tools
            anchors { right: parent.right; rightMargin: 6; verticalCenter: parent.verticalCenter }
            IconButton { visible: root.known; size: 12; icon: "preview"; anchors.verticalCenter: parent.verticalCenter; onClicked: root.act("case.dashboard", {}) }
            IconButton { visible: forensics.active; size: 12; icon: "folder"; anchors.verticalCenter: parent.verticalCenter; onClicked: app.terminalAt(forensics.dir) }
            IconButton { size: 12; icon: "refresh"; anchors.verticalCenter: parent.verticalCenter; onClicked: { root.follow(); forensics.reload() } }
            IconButton { size: 12; icon: "close"; anchors.verticalCenter: parent.verticalCenter; onClicked: app.runAction("toggle-case") }
        }
    }

    // ── no case here: start one ──
    Flickable {
        visible: !forensics.active
        anchors { left: parent.left; right: parent.right; top: header.bottom; bottom: messageBar.top; margins: 12 }
        contentHeight: start.implicitHeight
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        Column {
            id: start
            width: parent.width
            spacing: 8
            Text {
                width: parent.width
                wrapMode: Text.WordWrap
                textFormat: Text.PlainText
                text: root.creating
                    ? "A case records who authorized the work, what is in scope, the evidence and every step taken. Active steps (devices, hosts, app processes) are refused outside the scope."
                    : "No case in this space. Open a space in a case folder, or start a new case."
                color: theme.muted; font.family: theme.fontFamily; font.pixelSize: root.fs - 2
            }
            Button { visible: !root.creating; label: "New case…"; primary: true; onClicked: { root.creating = true; fTitle.focusInput() } }
            Column {
                visible: root.creating
                width: parent.width
                spacing: 6
                Label { text: "Title" }
                Field { id: fTitle; width: parent.width; placeholder: "What is being examined"; onSubmitted: fBy.focusInput() }
                Label { text: "Authorized by" }
                Field { id: fBy; width: parent.width; placeholder: "Who granted the authorization"; onSubmitted: fRef.focusInput() }
                Label { text: "Reference" }
                Field { id: fRef; width: parent.width; placeholder: "Contract, ticket or letter"; onSubmitted: fHosts.focusInput() }
                Label { text: "Hosts in scope" }
                Field { id: fHosts; width: parent.width; placeholder: "api.example.com, *.example.com, 10.0.0.0/24" }
                Label { text: "App packages in scope" }
                Field { id: fPackages; width: parent.width; placeholder: "com.example.app, com.example.*" }
                Label { text: "Devices (serials; emulators are allowed)" }
                Field { id: fDevices; width: parent.width; placeholder: "R58M12345" }
                Label { text: "Purpose" }
                Field { id: fPurpose; width: parent.width; placeholder: "The questions the investigation answers" }
                Label { text: "Folder" }
                Field { id: fDir; width: parent.width; placeholder: forensics.defaultCaseDir(fTitle.value) }
                Row {
                    spacing: 8
                    Button {
                        label: "Create case"; primary: true
                        enabled: fTitle.value.trim() !== "" && fBy.value.trim() !== "" && fRef.value.trim() !== "" && forensics.busy === 0
                        onClicked: root.create()
                    }
                    Button { label: "Cancel"; onClicked: root.creating = false }
                }
            }
        }
    }

    // ── a case that cannot be read: why, and nothing that would claim otherwise ──
    Column {
        visible: forensics.active && forensics.error !== ""
        anchors { left: parent.left; right: parent.right; top: header.bottom; margins: 12 }
        spacing: 8
        Value { width: parent.width; text: "This case cannot be read"; color: theme.red; font.bold: true }
        Label { width: parent.width; wrapMode: Text.WrapAnywhere; maximumLineCount: 8; text: forensics.error; color: theme.fg }
        Label { width: parent.width; wrapMode: Text.WrapAnywhere; text: forensics.dir }
        Row {
            spacing: 6
            Small { label: "Read again"; onClicked: { root.follow(); forensics.reload() } }
            Small { label: "Open a terminal there"; onClicked: app.terminalAt(forensics.dir) }
        }
    }

    // ── the case ──
    Column {
        id: body
        visible: root.known
        anchors { left: parent.left; right: parent.right; top: header.bottom; leftMargin: 12; rightMargin: 12 }
        spacing: 10

        Column {
            width: parent.width
            spacing: 3
            Value { width: parent.width; text: root.info.title || ""; font.bold: true; wrapMode: Text.WordWrap; maximumLineCount: 2 }
            Row {
                spacing: 6
                Tag { visible: !!root.info.status; text: root.info.status || ""; tone: root.info.status === "closed" ? theme.muted : theme.accent }
                Tag {
                    visible: root.info.authorization_problem !== undefined
                    text: root.info.authorization_problem ? "not authorized" : "authorized"
                    tone: root.info.authorization_problem ? theme.red : theme.green
                }
            }
            Label {
                width: parent.width
                wrapMode: Text.WordWrap
                text: root.info.authorization_problem ? root.info.authorization_problem
                    : "by " + (root.auth.authorized_by || "") + " · " + (root.auth.reference || "") + (root.auth.expires ? " · until " + root.auth.expires : "")
                color: root.info.authorization_problem ? theme.red : theme.muted
            }
            Label {
                visible: root.closed
                width: parent.width
                wrapMode: Text.WordWrap
                color: theme.yellow
                text: "Closed" + (root.info.closed ? " " + root.info.closed : "") + ": nothing more is recorded in this case. "
                      + "To work on it again, the lead or the examiner reopens it with case.update status=open and a reason."
            }
            Label {
                width: parent.width
                wrapMode: Text.WordWrap
                maximumLineCount: 3
                text: {
                    const parts = []
                    for (const k of ["hosts", "packages", "devices"])
                        if (root.targets[k] && root.targets[k].length) parts.push(k + ": " + root.targets[k].join(", "))
                    return parts.length ? parts.join("  ·  ") : "nothing in scope yet: case.scope adds hosts, packages and devices"
                }
            }
        }

        Row {
            width: parent.width
            spacing: 6
            Stat { label: "evidence"; value: root.summary.evidence || 0 }
            Stat { label: "verified"; value: root.summary.findings ? (root.summary.findings.verified || 0) : 0; tone: theme.green }
            Stat {
                label: "to review"
                value: root.summary.findings ? (root.summary.findings.draft || 0) + (root.summary.findings["needs-work"] || 0) : 0
                tone: value > 0 ? theme.yellow : theme.fg
            }
            Stat {
                label: "open tasks"
                value: root.summary.tasks ? (root.summary.tasks.open || 0) + (root.summary.tasks.claimed || 0) + (root.summary.tasks.blocked || 0) : 0
            }
        }

        Flow {
            width: parent.width
            spacing: 6
            Small {
                label: "Verify"; enabled: forensics.busy === 0
                onClicked: root.act("case.verify", {}, (r) => {
                    root.message = r.ok ? "Integrity verified: the custody chain, the state files, the reviews and every evidence hash match."
                                        : "Verification FAILED: " + root.problems(r)
                    root.messageError = !r.ok
                })
            }
            Small { label: "Report"; enabled: forensics.busy === 0; onClicked: root.act("report.build", {}, (r) => { root.say("Report: " + r.path); app.openFile(r.path) }) }
            Small { label: "Dashboard"; onClicked: root.act("case.dashboard", {}, (r) => { if (r.note) root.say(r.note) }) }
        }

        Column {
            width: parent.width
            spacing: 4
            // who is on the team: the pane, the agent CLI and, for opencode, the agent and session it runs (the
            // session links the member's custody entries to its transcript)
            Repeater {
                model: root.team
                delegate: Row {
                    required property var modelData
                    width: parent.width
                    spacing: 6
                    Tag { text: modelData.role || ""; tone: theme.blue }
                    Label {
                        width: parent.width - 100
                        anchors.verticalCenter: parent.verticalCenter
                        text: {
                            const m = modelData
                            const parts = []
                            if (m.pane !== undefined) parts.push("pane " + m.pane)
                            parts.push((m.agent || "agent") + (m.harness_agent ? " " + m.harness_agent : ""))
                            if (m.model) parts.push(m.model)
                            if (m.session) parts.push(m.session)
                            return parts.join(" · ")
                        }
                    }
                }
            }
            Label { visible: !root.closed; text: "Team: launch an agent in a role" }
            Flow {
                visible: !root.closed
                width: parent.width
                spacing: 5
                Repeater {
                    model: forensics.roles
                    delegate: Small {
                        required property var modelData
                        label: modelData.name
                        onClicked: root.act("team.launch", { role: modelData.name }, (r) => root.say(modelData.title + " started in pane " + r.pane))
                    }
                }
            }
        }

        Row {
            spacing: 14
            Repeater {
                model: [{ key: "findings", label: "Findings" }, { key: "board", label: "Board" }, { key: "evidence", label: "Evidence" }, { key: "activity", label: "Activity" }]
                delegate: Text {
                    required property var modelData
                    text: modelData.label
                    textFormat: Text.PlainText
                    color: root.section === modelData.key ? theme.fg : theme.muted
                    font.family: theme.fontFamily; font.pixelSize: root.fs - 1
                    font.bold: root.section === modelData.key
                    MouseArea { anchors.fill: parent; cursorShape: Qt.PointingHandCursor; onClicked: root.section = parent.modelData.key }
                }
            }
        }
    }

    ListView {
        id: list
        visible: root.known
        anchors { left: parent.left; right: parent.right; top: body.bottom; topMargin: 6; bottom: messageBar.top }
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        spacing: 1
        // models that change row by row as the case does: delegates, typed text and the scroll position stay
        model: root.section === "findings" ? forensics.findingList : root.section === "board" ? forensics.taskList
             : root.section === "evidence" ? forensics.evidenceList : forensics.custodyList
        delegate: Rectangle {
            id: row
            required property var record
            width: list.width
            height: content.implicitHeight + 10
            color: hover.hovered ? theme.panel : "transparent"
            HoverHandler { id: hover }
            Column {
                id: content
                x: 12; y: 5
                width: parent.width - 24
                spacing: 3

                // findings: severity, title, review state, and the review itself for drafts
                Row {
                    visible: root.section === "findings"
                    width: parent.width
                    spacing: 6
                    Rectangle { width: 7; height: 7; radius: 4; anchors.verticalCenter: parent.verticalCenter; color: root.severityColor(row.record.severity) }
                    Value { width: parent.width - 120; text: (row.record.id || "") + "  " + (row.record.title || "") }
                    Tag { text: row.record.status || ""; tone: root.statusColor(row.record.status) }
                }
                Label {
                    visible: root.section === "findings"
                    width: parent.width
                    text: (row.record.severity || "") + " · by " + (row.record.author || "") + " · evidence " + ((row.record.evidence || []).join(" "))
                }
                Label {
                    visible: root.section === "findings" && !!row.record.review_stale
                    width: parent.width
                    wrapMode: Text.WordWrap
                    color: theme.red
                    text: "review stale: " + (row.record.review_stale_reason || "the finding or its evidence changed after it was verified")
                }
                Row {
                    readonly property bool reviewable: !root.closed && (row.record.status === "draft" || row.record.status === "needs-work")
                    visible: root.section === "findings" && reviewable && !(root.reviewing === row.record.id && root.reviewingDir === forensics.dir)
                    spacing: 5
                    Small { label: "Verify"; onClicked: { root.startReview(row.record.id, "verified"); notes.focusInput() } }
                    Small { label: "Refute"; onClicked: { root.startReview(row.record.id, "refuted"); notes.focusInput() } }
                    Small { label: "Needs work"; onClicked: { root.startReview(row.record.id, "needs-work"); notes.focusInput() } }
                }
                Column {
                    id: reviewBox
                    readonly property bool open: root.section === "findings" && root.reviewing === row.record.id && root.reviewingDir === forensics.dir
                                                 && (row.record.status === "draft" || row.record.status === "needs-work")
                    // the rule nebula applies to the notes (finding.review): a verification names what it re-checked
                    readonly property int least: root.verdict === "verified" ? 40 : 20
                    readonly property bool enough: notes.value.trim().length >= least
                    visible: open
                    width: parent.width
                    spacing: 4
                    Label { text: "How you checked it (" + root.verdict + ")" }
                    Field {
                        id: notes
                        width: parent.width
                        text: root.reviewNotes
                        placeholder: "Reproduced from E-0003 with …"
                        onValueChanged: if (root.reviewing === row.record.id) root.reviewNotes = value
                        onSubmitted: if (reviewBox.enough) root.review(row.record.id, root.verdict, value.trim())
                    }
                    Label {
                        width: parent.width
                        wrapMode: Text.WordWrap
                        text: (root.verdict === "verified"
                               ? "At least 40 characters that name an id this finding cites (" + ((row.record.evidence || []).join(", ") || "none yet")
                                 + ") and how you re-checked it."
                               : "At least 20 characters: what does not hold, or what is missing.")
                              + "  " + notes.value.trim().length + "/" + reviewBox.least
                    }
                    Row {
                        spacing: 5
                        Small { label: "Record review"; primary: true; enabled: reviewBox.enough; onClicked: root.review(row.record.id, root.verdict, notes.value.trim()) }
                        Small { label: "Cancel"; onClicked: root.endReview() }
                    }
                }

                // board: role, task, status
                Row {
                    visible: root.section === "board"
                    width: parent.width
                    spacing: 6
                    Tag { text: row.record.role || "any"; tone: theme.blue }
                    Value { width: parent.width - 150; text: (row.record.id || "") + "  " + (row.record.title || "") }
                    Tag { text: row.record.status || ""; tone: root.statusColor(row.record.status) }
                }
                Label {
                    visible: root.section === "board" && !!(row.record.result || row.record.claimed_by)
                    width: parent.width
                    text: (row.record.claimed_by ? row.record.claimed_by + ": " : "") + (row.record.result || "")
                }

                // evidence: name, size, hash, how it was obtained
                Value { visible: root.section === "evidence"; width: parent.width; text: (row.record.id || "") + "  " + (row.record.name || "") }
                Label {
                    visible: root.section === "evidence"
                    width: parent.width
                    text: root.size(row.record.size || 0) + " · sha256 " + String(row.record.sha256 || "").slice(0, 16) + "… · " + (row.record.method || "")
                }

                // activity: the custody log, newest first; on a closed case the post-closure journal before it
                Row {
                    visible: root.section === "activity"
                    width: parent.width
                    spacing: 8
                    Label { width: 62; text: String(row.record.time || "").slice(11, 19) }
                    Label { width: 80; text: row.record.actor || ""; color: theme.accent }
                    Value {
                        width: parent.width - 158 - (afterClose.visible ? afterClose.width + 8 : 0)
                        text: (row.record.action || "") + (row.record.details && row.record.details.outcome === "refused" ? " (refused)" : "")
                        font.pixelSize: root.fs - 2
                    }
                    Tag { id: afterClose; visible: !!row.record.after_close; text: "after close"; tone: theme.muted }
                }
            }
            MouseArea {
                visible: root.section === "evidence"
                anchors.fill: parent
                cursorShape: Qt.PointingHandCursor
                onClicked: root.act("evidence.get", { id: row.record.id }, (r) => root.say(r.path || r.file))
            }
        }
        Text {
            visible: list.count === 0
            anchors.centerIn: parent
            textFormat: Text.PlainText
            text: root.section === "findings" ? "no findings yet" : root.section === "board" ? "no tasks yet" : root.section === "evidence" ? "no evidence yet" : "nothing recorded yet"
            color: theme.muted; font.family: theme.fontFamily; font.pixelSize: root.fs - 2
        }
    }

    // ── what the last action said ──
    Rectangle {
        id: messageBar
        anchors { left: parent.left; right: parent.right; bottom: parent.bottom }
        height: root.message !== "" || forensics.busy > 0 ? msg.implicitHeight + 12 : 0
        color: theme.panel
        clip: true
        Text {
            id: msg
            x: 12; y: 6
            width: parent.width - 24
            textFormat: Text.PlainText
            wrapMode: Text.WrapAnywhere
            maximumLineCount: 6
            elide: Text.ElideRight
            text: root.message !== "" ? root.message : "working…"
            color: root.messageError ? theme.red : theme.muted
            font.family: theme.fontFamily; font.pixelSize: root.fs - 3
            MouseArea { anchors.fill: parent; onClicked: root.message = "" }
        }
    }
}
