import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

ApplicationWindow {
    id: win
    width: 1040
    height: 720
    minimumWidth: 720
    minimumHeight: 480
    visible: true
    title: "GSD"
    // Back in front, perhaps on a new day: what is due is counted from today.
    onActiveChanged: if (active) backend.checkDay()
    color: theme.background

    Material.theme: theme.light ? Material.Light : Material.Dark
    Material.accent: theme.accent
    Material.background: theme.background
    Material.foreground: theme.foreground

    readonly property bool rightToLeft: Qt.application.layoutDirection === Qt.RightToLeft
    readonly property color muted: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.62)

    // GSD's four quadrant colors, the same on every platform: rust, tide,
    // ochre and slate, in the shade that reads on a light or a dark theme.
    readonly property var quadrantInks: theme.light ? ["#B23A2E", "#2C6680", "#74591C", "#615B54"]
                                                    : ["#E0705F", "#6FAACB", "#CFB266", "#A9A096"]
    readonly property var quadrantNames: [qsTr("Do First"), qsTr("Schedule"), qsTr("Delegate"), qsTr("Eliminate")]
    readonly property var quadrantHints: [qsTr("Urgent and important"), qsTr("Important, not urgent"),
                                          qsTr("Urgent, not important"), qsTr("Neither")]

    // Single-key shortcuts are off while a text field has the keyboard, or
    // typing a title would complete and delete tasks.
    readonly property bool typing: captureField.activeFocus || matrixSearchField.activeFocus
                                   || editor.opened || commandPalette.opened
                                   || importDialog.opened || confirmDialog.opened || snoozeMenu.opened
                                   || settingsDialog.opened || viewMenu.opened || viewEditor.opened
                                   || accountDialog.opened || syncHistoryDialog.opened || deleteAccountDialog.opened
                                   || e2eeDialog.opened || e2eeRecoveryDialog.opened
                                   || savedPane.searching || savedNotesDialog.opened || savedReturnDialog.opened
                                   || sweepDialog.opened || dashboardDialog.opened
                                   || taskActionMenu.opened || taskDetailDialog.opened || shareTaskDialog.opened
    // Nothing else opens over a dialog that is waiting for an answer.
    readonly property bool asking: editor.opened || importDialog.opened || confirmDialog.opened
                                   || accountDialog.opened || deleteAccountDialog.opened
                                   || e2eeDialog.opened || e2eeRecoveryDialog.opened
                                   || savedNotesDialog.opened || savedReturnDialog.opened || shareTaskDialog.opened

    // What the window shows: matrix (0), archive (1), trash (2), smart view (3), or Saved (4).
    property int mode: 0
    readonly property bool inMatrix: mode === 0 && !typing
    readonly property bool inShelf: (mode === 1 || mode === 2) && !typing
    // A smart view's list. A task's own keys work in it as in the matrix.
    readonly property bool inView: mode === 3 && !typing
    readonly property bool inSaved: mode === 4 && !typing
    readonly property bool inTasks: (mode === 0 || mode === 3) && !typing
    readonly property var shelf: mode === 1 ? archivePane : trashPane
    function show(view) {
        mode = view
        matrix.forceActiveFocus()
    }
    // Only its own mode has a smart view open, and leaving Saved clears its filter.
    onModeChanged: {
        if (mode !== 3)
            backend.viewId = ""
        if (mode !== 4)
            backend.saved.filter = ""
    }
    function openView(id) {
        backend.viewId = id
        if (backend.viewId !== "")
            show(3)
    }
    // The built-in views' names, in the user's language. A view of the
    // user's own keeps the name it was given.
    readonly property var viewNames: ({
        "today-focus": qsTr("Today's Focus"), "this-week": qsTr("This Week"), "overdue": qsTr("Overdue Backlog"),
        "no-deadline": qsTr("No Deadline"), "recently-added": qsTr("Recently Added"),
        "weeks-wins": qsTr("This Week's Wins"), "all-completed": qsTr("All Completed"),
        "recurring": qsTr("Recurring Tasks"), "ready-to-work": qsTr("Ready to Work")
    })
    function viewLabel(id, name) {
        return viewNames[id] !== undefined ? viewNames[id] : name
    }
    // What a view with no tasks says.
    function viewEmpty(id) {
        return id === "overdue" ? qsTr("Nothing overdue")
             : id === "weeks-wins" ? qsTr("No wins yet this week")
             : qsTr("No tasks match this view")
    }
    function emptyTrash() {
        if (backend.trashed.count > 0)
            confirmDialog.ask(qsTr("Empty the trash?"),
                              qsTr("%Ln tasks will be gone for good. This can't be undone.", "", backend.trashed.count),
                              qsTr("Empty the trash"), () => backend.emptyTrash())
    }

    // Takes the language so the digits follow a switch of it.
    // How the sync is doing, in a sentence. Takes the language so the
    // sentence follows a switch of it.
    function syncStatus(language) {
        if (sync.health === "e2ee-alarm")
            return qsTr("Encryption security warning. Open Settings to review.")
        if (sync.health === "locked")
            return qsTr("Encrypted sync is locked. Open Settings to unlock.")
        if (sync.health === "offline")
            return qsTr("The server cannot be reached. Your changes are kept, and sent once it can be.")
        if (sync.health === "failed")
            return qsTr("%Ln changes could not be sent. Sync now tries them again.", "", sync.failed)
        if (sync.health === "stale")
            return qsTr("Changes have waited more than an hour to be sent.")
        if (sync.health === "error")
            return qsTr("The last sync did not finish. It will be tried again.")
        if (sync.lastSyncedMs === 0)
            return sync.busy ? qsTr("Syncing…") : qsTr("Not synced yet")
        const when = new Date(sync.lastSyncedMs)
        // The time is enough for today; an older sync says its day too.
        const today = when.toDateString() === new Date().toDateString()
        const synced = qsTr("Synced %1").arg(today ? when.toLocaleTimeString(Qt.locale(), Locale.ShortFormat)
                                                   : when.toLocaleString(Qt.locale(), Locale.ShortFormat))
        return sync.pending > 0 ? synced + " · " + qsTr("%Ln changes wait to be sent", "", sync.pending) : synced
    }
    // The same in a word or two, for the foot of the window.
    function syncWord(language) {
        if (sync.asking || sync.health === "expired")
            return qsTr("Signed out")
        if (sync.health === "e2ee-alarm")
            return qsTr("Security warning")
        if (sync.health === "locked")
            return qsTr("Locked")
        if (sync.health === "offline")
            return qsTr("Offline")
        if (sync.health === "failed" || sync.health === "stale" || sync.health === "error")
            return qsTr("Sync needs a look")
        return sync.lastSyncedMs === 0 ? qsTr("Syncing…") : qsTr("Synced")
    }

    function digits(count, language) {
        return count.toLocaleString(Qt.locale(), 'f', 0)
    }
    Connections {
        target: backend
        // The reminder for a task was pressed: the task is selected by
        // now, and the window comes forward with the matrix showing.
        function onReminderOpened(id) {
            if (!win.asking)
                win.show(0)
            win.requestActivate()
        }
        function onSweepReminderOpened() {
            if (!win.asking)
                sweepDialog.openSweep()
            win.requestActivate()
        }
        function onMatrixSearchChanged() {
            if (matrixSearchField.text !== backend.matrixSearch)
                matrixSearchField.text = backend.matrixSearch
        }
        function onBackupExported(ok) {
            if (ok) {
                confirmDialog.hasExported = true
                deleteAccountDialog.hasExported = true
            }
        }
    }
    function startImport() {
        captureProblem.text = ""
        backend.chooseImport()
    }
    function startExport() {
        captureProblem.text = ""
        backend.chooseExport()
    }
    readonly property bool hasSelection: backend.selectedId !== ""
    property int captureOverride: -1
    property bool pendingUndoNotice: false
    property bool noticeCanUndo: false
    readonly property var pinnedOrActiveViews: (backend.views || []).filter(
        v => v.pinned || (win.mode === 3 && v.id === backend.viewId))

    function cycleCaptureQuadrant() {
        captureOverride = captureOverride >= 3 ? -1 : captureOverride + 1
    }
    function submitCapture() {
        if (captureField.text.trim() === "") {
            captureField.forceActiveFocus()
            return
        }
        captureProblem.text = backend.capture(captureField.text, captureOverride)
        if (captureProblem.text === "") {
            captureField.clear()
            captureOverride = -1
            win.mode = 0
        }
    }
    function openFullComposer(quadrant) {
        const q = quadrant >= 0 ? quadrant : captureOverride
        editor.openCreate(captureField.text, q)
        captureField.clear()
        captureOverride = -1
        captureProblem.text = ""
    }

    // Cross-quadrant pointer drag state.
    property string draggingTaskId: ""
    property string draggingTaskTitle: ""
    property int dragTargetQuadrant: -1
    property real dragX: 0
    property real dragY: 0

    function quadrantAtPoint(pt) {
        for (let i = 0; i < 4; ++i) {
            const p = paneRepeater.itemAt(i)
            if (!p)
                continue
            const local = matrix.mapToItem(p, pt.x, pt.y)
            if (local.x >= 0 && local.x <= p.width && local.y >= 0 && local.y <= p.height)
                return i
        }
        return -1
    }
    function updateDrag(taskId, taskTitle, sourceItem, localX, localY) {
        const pt = sourceItem.mapToItem(matrix, localX, localY)
        draggingTaskId = taskId
        draggingTaskTitle = taskTitle
        dragX = pt.x
        dragY = pt.y
        dragTargetQuadrant = quadrantAtPoint(pt)
    }
    function finishDrag(taskId, sourceItem, localX, localY) {
        if (taskId !== "" && sourceItem) {
            const pt = sourceItem.mapToItem(matrix, localX, localY)
            const target = quadrantAtPoint(pt)
            if (target >= 0)
                backend.moveToQuadrant(taskId, target)
        }
        draggingTaskId = ""
        draggingTaskTitle = ""
        dragTargetQuadrant = -1
    }

    // The time, for the rows whose timer runs. It ticks only while one
    // does and the window shows: each second while the window is the one
    // in use, and each minute, without the seconds, while it is not.
    property double clock: backend.now()
    Timer {
        running: backend.runningTimers > 0 && win.visible
        interval: win.active ? 1000 : 60000
        repeat: true
        triggeredOnStart: true
        onTriggered: win.clock = backend.now()
    }

    // A window's shortcuts are not heard while a dialog or popup is up, so
    // each of those carries the keys that work inside it.
    Shortcut { sequence: "?"; enabled: !win.typing; onActivated: help.open() }
    Shortcut { sequence: "Q"; enabled: !win.typing; onActivated: Qt.quit() }
    Shortcut {
        sequence: "N"
        enabled: !win.typing
        onActivated: {
            win.mode = 0
            captureField.forceActiveFocus()
        }
    }
    Shortcut {
        sequence: "Shift+N"
        enabled: !win.typing
        onActivated: win.openFullComposer(-1)
    }
    Shortcut { sequence: "C"; enabled: !win.typing; onActivated: backend.showCompleted = !backend.showCompleted }
    // The matrix's keys. Several of them mean something else in the archive
    // and the trash, so each belongs to one view only.
    Shortcut { sequence: "Space"; enabled: win.inTasks && win.hasSelection; onActivated: backend.toggleCompleted(backend.selectedId) }
    Shortcut { sequences: ["Return", "Enter", "E"]; enabled: win.inTasks && win.hasSelection; onActivated: editor.openFor(backend.selectedId) }
    Shortcut { sequence: "I"; enabled: win.inTasks && win.hasSelection; onActivated: taskDetailDialog.openFor(backend.selectedId) }
    Shortcut { sequence: "Ctrl+Shift+C"; enabled: win.inTasks && win.hasSelection; onActivated: shareTaskDialog.openFor(backend.selectedId) }
    Shortcut { sequences: ["Delete", "D"]; enabled: win.inTasks && win.hasSelection; onActivated: backend.remove(backend.selectedId) }
    Shortcut { sequence: "A"; enabled: win.inTasks && win.hasSelection; onActivated: backend.archive(backend.selectedId) }
    Shortcut { sequence: "B"; enabled: win.inTasks && win.hasSelection; onActivated: backend.moveToSaved(backend.selectedId) }
    Shortcut { sequence: "Ctrl+F"; enabled: win.inTasks; onActivated: matrixSearchField.forceActiveFocus() }
    Shortcut { sequence: "U"; enabled: win.inTasks && win.hasSelection; onActivated: backend.markUrgent(backend.selectedId) }
    Shortcut { sequence: "F"; enabled: win.inTasks && win.hasSelection; onActivated: backend.toggleTodayPick(backend.selectedId) }
    Shortcut { sequence: "Ctrl+D"; enabled: win.inTasks && win.hasSelection; onActivated: backend.duplicateTask(backend.selectedId) }
    Shortcut { sequence: "Z"; enabled: win.inTasks && win.hasSelection; onActivated: snoozeMenu.openFor(backend.selectedId) }
    Shortcut { sequence: "S"; enabled: win.inTasks && win.hasSelection; onActivated: backend.toggleTimer(backend.selectedId) }
    Shortcut { sequences: ["Up", "K"]; enabled: win.inMatrix; onActivated: backend.moveSelection(0, -1) }
    Shortcut { sequences: ["Up", "K"]; enabled: win.inView; onActivated: backend.moveInView(-1) }
    Shortcut { sequences: ["Down", "J"]; enabled: win.inView; onActivated: backend.moveInView(1) }
    Shortcut { sequences: ["Down", "J"]; enabled: win.inMatrix; onActivated: backend.moveSelection(0, 1) }
    // Left and right follow the screen, so they swap when the window mirrors.
    Shortcut { sequences: ["Left", "H"]; enabled: win.inMatrix; onActivated: backend.moveSelection(win.rightToLeft ? 1 : -1, 0) }
    Shortcut { sequences: ["Right", "L"]; enabled: win.inMatrix; onActivated: backend.moveSelection(win.rightToLeft ? -1 : 1, 0) }
    Shortcut { sequence: "1"; enabled: win.inTasks && win.hasSelection; onActivated: backend.moveToQuadrant(backend.selectedId, 0) }
    Shortcut { sequence: "2"; enabled: win.inTasks && win.hasSelection; onActivated: backend.moveToQuadrant(backend.selectedId, 1) }
    Shortcut { sequence: "3"; enabled: win.inTasks && win.hasSelection; onActivated: backend.moveToQuadrant(backend.selectedId, 2) }
    Shortcut { sequence: "4"; enabled: win.inTasks && win.hasSelection; onActivated: backend.moveToQuadrant(backend.selectedId, 3) }
    // Into Saved, the archive, the trash, sweep, and dashboard, and back out.
    Shortcut { sequence: "Shift+S"; enabled: !win.typing; onActivated: win.show(4) }
    Shortcut { sequence: "Shift+A"; enabled: !win.typing; onActivated: win.show(1) }
    Shortcut { sequence: "T"; enabled: !win.typing; onActivated: win.show(2) }
    Shortcut { sequence: "W"; enabled: !win.typing; onActivated: sweepDialog.openSweep() }
    Shortcut { sequence: "G"; enabled: !win.typing; onActivated: dashboardDialog.open() }
    Shortcut { sequences: ["Escape", "M"]; enabled: win.inShelf || win.inView || win.inSaved; onActivated: win.show(0) }
    Shortcut { sequence: "V"; enabled: !win.typing; onActivated: viewMenu.open() }
    // Their keys: along the list, bring a task back, or delete it for good.
    Shortcut { sequences: ["Up", "K"]; enabled: win.inShelf; onActivated: win.shelf.step(-1) }
    Shortcut { sequences: ["Down", "J"]; enabled: win.inShelf; onActivated: win.shelf.step(1) }
    Shortcut { sequence: "R"; enabled: win.inShelf; onActivated: win.shelf.restoreCurrent() }
    Shortcut { sequences: ["Delete", "D"]; enabled: win.inShelf; onActivated: win.shelf.removeCurrent() }
    // Saved's keys: step, edit notes, return to matrix, delete to trash, or focus search.
    Shortcut { sequences: ["Up", "K"]; enabled: win.inSaved; onActivated: savedPane.step(-1) }
    Shortcut { sequences: ["Down", "J"]; enabled: win.inSaved; onActivated: savedPane.step(1) }
    Shortcut { sequences: ["Return", "Enter", "E"]; enabled: win.inSaved; onActivated: savedPane.editCurrentNotes() }
    Shortcut { sequence: "R"; enabled: win.inSaved; onActivated: savedPane.returnCurrent() }
    Shortcut { sequences: ["Delete", "D"]; enabled: win.inSaved; onActivated: savedPane.deleteCurrent() }
    Shortcut { sequence: "Ctrl+F"; enabled: win.inSaved; onActivated: savedPane.focusSearch() }
    // In a text field these two belong to the text.
    Shortcut { sequences: [StandardKey.Undo]; enabled: !win.typing && backend.canUndo; onActivated: backend.undo() }
    Shortcut { sequences: [StandardKey.Redo]; enabled: !win.typing && backend.canRedo; onActivated: backend.redo() }
    Shortcut { sequence: "Ctrl+K"; enabled: !win.asking; onActivated: commandPalette.open() }
    Shortcut { sequence: "Ctrl+,"; enabled: !win.typing; onActivated: settingsDialog.open() }
    Shortcut { sequence: "/"; enabled: !win.typing; onActivated: commandPalette.open() }
    Shortcut { sequence: "Ctrl+O"; enabled: !win.asking && !commandPalette.opened; onActivated: win.startImport() }
    Shortcut { sequence: "Ctrl+E"; enabled: !win.asking && !commandPalette.opened; onActivated: win.startExport() }

    Connections {
        target: backend
        // A view that is gone, deleted or replaced away, leaves its list.
        function onViewChanged() {
            if (backend.viewId === "" && win.mode === 3)
                win.show(0)
        }
        function onHistoryChanged() {
            if (!backend.canUndo) {
                win.pendingUndoNotice = false
                win.noticeCanUndo = false
                return
            }
            win.pendingUndoNotice = true
            Qt.callLater(() => { win.pendingUndoNotice = false })
        }
        function onNotice(text) {
            win.noticeCanUndo = win.pendingUndoNotice && backend.canUndo
            win.pendingUndoNotice = false
            notice.text = text
            noticeTimer.restart()
        }
        function onProblem(text) {
            captureProblem.text = text
        }
        function onPendingImportChanged() {
            if (importDialog.pending.file !== undefined)
                importDialog.open()
            else
                importDialog.close()
        }
    }

    // Right-to-left languages mirror the window; the Translator sets the
    // application's layout direction.
    Item {
        id: matrix
        anchors.fill: parent
        focus: true
        LayoutMirroring.enabled: win.rightToLeft
        LayoutMirroring.childrenInherit: true

        ColumnLayout {
            anchors.fill: parent
            anchors.margins: 16
            spacing: 12

            // The header: whose window this is, and the capture bar, one
            // line in, one task out.
            RowLayout {
                Layout.fillWidth: true
                spacing: 12

                // The GSD mark with its name beside it, or the mark alone
                // where the window is narrow. The files are the brand's
                // own, in its pigments for a light ground and for a dark
                // one, and are shown as they are: not coloured by the
                // theme, not mirrored, the name never smaller than the 40
                // pixels the brand asks for, and with a tile's width of
                // room around them.
                Image {
                    objectName: "brand"
                    readonly property bool named: win.width >= 900
                    Layout.alignment: Qt.AlignVCenter
                    Layout.leftMargin: 2
                    Layout.rightMargin: 6
                    Layout.preferredHeight: named ? 40 : 32
                    Layout.preferredWidth: named ? 122 : 32
                    source: "qrc:/gsd-" + (named ? "lockup" : "mark") + (theme.light ? "" : "-dark") + ".svg"
                    sourceSize: Qt.size(width, height)
                    fillMode: Image.PreserveAspectFit
                    Accessible.role: Accessible.Graphic
                    Accessible.name: "GSD Task Manager"
                }

                TextField {
                    id: captureField
                    objectName: "capture"
                    Layout.fillWidth: true
                    placeholderText: qsTr("Capture a task: !! for urgent and important, ! urgent, * important, #tag")
                    Material.roundedScale: theme.radius
                    readonly property var parsed: backend.preview(text)
                    onTextEdited: captureProblem.text = ""
                    onAccepted: win.submitCapture()
                    Keys.onPressed: event => {
                        if (event.matches(StandardKey.Paste) && backend.hasMultiLineClipboard()) {
                            captureProblem.text = backend.captureLines(backend.clipboardText(), win.captureOverride)
                            if (captureProblem.text === "") {
                                captureField.clear()
                                win.captureOverride = -1
                                win.mode = 0
                            }
                            event.accepted = true
                        } else if ((event.modifiers & Qt.ControlModifier)
                                   && (event.key === Qt.Key_Return || event.key === Qt.Key_Enter)) {
                            win.openFullComposer(-1)
                            event.accepted = true
                        }
                    }
                    Keys.onEscapePressed: matrix.forceActiveFocus()
                }

                // Where the task will land, as it is typed; clicking cycles an explicit override.
                Rectangle {
                    objectName: "captureQuadrantPill"
                    Layout.minimumWidth: 88
                    implicitWidth: captureQuadrantLabel.implicitWidth + 20
                    implicitHeight: 34
                    radius: Math.min(17, theme.radius + 12)
                    color: capturePillMouse.containsMouse
                               ? Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.1)
                               : Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.04)
                    border.color: win.captureOverride >= 0
                                      ? win.quadrantInks[win.captureOverride]
                                      : Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.18)

                    Label {
                        id: captureQuadrantLabel
                        objectName: "captureQuadrant"
                        anchors.centerIn: parent
                        readonly property bool resting: captureField.text.trim() === "" && win.captureOverride < 0
                        readonly property int effectiveQuadrant: win.captureOverride >= 0
                                                                     ? win.captureOverride
                                                                     : captureField.parsed.quadrant
                        text: resting ? qsTr("Auto") : win.quadrantNames[effectiveQuadrant]
                        color: resting ? win.muted : win.quadrantInks[effectiveQuadrant]
                        font.bold: !resting
                        font.pixelSize: 12
                    }
                    MouseArea {
                        id: capturePillMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: win.cycleCaptureQuadrant()
                    }
                    ToolTip.visible: capturePillMouse.containsMouse
                    ToolTip.delay: 400
                    ToolTip.text: qsTr("Click to cycle target quadrant")
                }

                Chip {
                    objectName: "captureDetailsBtn"
                    text: qsTr("Details")
                    on: false
                    onClicked: win.openFullComposer(-1)
                }

                AccentButton {
                    objectName: "captureAddBtn"
                    text: qsTr("Add")
                    implicitHeight: 34
                    onClicked: win.submitCapture()
                }
            }

            // A missing or unreadable data file is said here, never hidden.
            Label {
                objectName: "storeProblem"
                Layout.fillWidth: true
                visible: text !== ""
                text: backend.storeProblem
                color: theme.colors.red || theme.accent
                wrapMode: Text.Wrap
            }
            Label {
                id: captureProblem
                objectName: "captureProblem"
                Layout.fillWidth: true
                visible: text !== ""
                color: theme.colors.red || theme.accent
                wrapMode: Text.Wrap
            }

            // Matrix summary caption, pinned smart views strip, and live in-matrix filter.
            RowLayout {
                id: matrixToolbar
                objectName: "matrixToolbar"
                Layout.fillWidth: true
                visible: (win.mode === 0 || win.mode === 3)
                         && (backend.taskCount > 0 || win.pinnedOrActiveViews.length > 0
                             || backend.matrixSearch !== "" || matrixSearchField.activeFocus || win.mode === 3)
                spacing: 8

                RowLayout {
                    spacing: 6

                    Rectangle {
                        implicitWidth: activeCapLabel.implicitWidth + 14
                        implicitHeight: 24
                        radius: Math.min(12, theme.radius + 8)
                        color: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.07)
                        Label {
                            id: activeCapLabel
                            objectName: "matrixCaptionActive"
                            anchors.centerIn: parent
                            text: qsTr("%1 active").arg(win.digits(backend.matrixCaption.active || 0, translator.language))
                            font.pixelSize: 12
                            font.bold: true
                        }
                    }
                    Rectangle {
                        implicitWidth: doneCapLabel.implicitWidth + 14
                        implicitHeight: 24
                        radius: Math.min(12, theme.radius + 8)
                        color: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.05)
                        Label {
                            id: doneCapLabel
                            objectName: "matrixCaptionDone"
                            anchors.centerIn: parent
                            text: qsTr("%1 done").arg(win.digits(backend.matrixCaption.completed || 0, translator.language))
                            color: win.muted
                            font.pixelSize: 12
                        }
                    }
                    Rectangle {
                        visible: (backend.matrixCaption.overdue || 0) > 0
                        implicitWidth: overdueCapLabel.implicitWidth + 14
                        implicitHeight: 24
                        radius: Math.min(12, theme.radius + 8)
                        color: Qt.tint(theme.background, Qt.rgba(1, 0.2, 0.2, 0.14))
                        Label {
                            id: overdueCapLabel
                            objectName: "matrixCaptionOverdue"
                            anchors.centerIn: parent
                            text: qsTr("%1 overdue").arg(win.digits(backend.matrixCaption.overdue || 0, translator.language))
                            color: theme.colors.red || theme.accent
                            font.pixelSize: 12
                            font.bold: true
                        }
                    }
                }

                Flow {
                    id: smartViewStrip
                    objectName: "smartViewStrip"
                    Layout.fillWidth: true
                    visible: (win.mode === 0 || win.mode === 3) && win.pinnedOrActiveViews.length > 0
                    spacing: 8

                    Chip {
                        objectName: "stripAllTasks"
                        text: qsTr("All tasks")
                        on: win.mode === 0
                        onClicked: win.show(0)
                    }
                    Repeater {
                        model: win.pinnedOrActiveViews
                        delegate: Chip {
                            required property var modelData
                            objectName: "stripView-" + modelData.id
                            text: win.viewLabel(modelData.id, modelData.name) + " · "
                                  + win.digits(modelData.count, translator.language)
                            on: win.mode === 3 && backend.viewId === modelData.id
                            onClicked: win.openView(modelData.id)
                        }
                    }
                    Chip {
                        objectName: "stripMoreViews"
                        text: qsTr("Views…")
                        on: false
                        onClicked: viewMenu.open()
                    }
                }

                Item {
                    Layout.fillWidth: !smartViewStrip.visible
                }

                TextField {
                    id: matrixSearchField
                    objectName: "matrixSearch"
                    Layout.preferredWidth: 200
                    placeholderText: qsTr("Filter tasks…")
                    Material.roundedScale: theme.radius
                    onTextChanged: {
                        if (backend.matrixSearch !== text)
                            backend.matrixSearch = text
                    }
                    Keys.onEscapePressed: event => {
                        if (text !== "") {
                            text = ""
                            backend.matrixSearch = ""
                        }
                        matrix.forceActiveFocus()
                        event.accepted = true
                    }
                    Keys.onDownPressed: matrix.forceActiveFocus()
                }
                ToolButton {
                    objectName: "matrixSearchClear"
                    visible: matrixSearchField.text !== ""
                    text: "×"
                    Accessible.name: qsTr("Clear search")
                    onClicked: {
                        matrixSearchField.text = ""
                        backend.matrixSearch = ""
                        matrix.forceActiveFocus()
                    }
                }
            }

            TodayStrip {
                id: todayStrip
                Layout.fillWidth: true
                visible: win.mode === 0 && backend.taskCount > 0
                         && (picks.length > 0 || backend.todayNeedsTidy || backend.todayHasFreeSlot
                             || backend.sweepEntryShown)
                inks: win.quadrantInks
                quadrantNames: win.quadrantNames
                onOpenTask: taskId => editor.openFor(taskId)
                onOpenSweep: () => sweepDialog.openSweep()
            }

            StackLayout {
                Layout.fillWidth: true
                Layout.fillHeight: true
                currentIndex: win.mode

            Item {
                Layout.fillWidth: true
                Layout.fillHeight: true

                GridLayout {
                    anchors.fill: parent
                    visible: !filteredEmptyBox.visible
                    columns: 2
                    rowSpacing: 12
                    columnSpacing: 12
                    uniformCellWidths: true
                    uniformCellHeights: true

                    Repeater {
                        id: paneRepeater
                        model: 4
                        delegate: QuadrantPane {
                            required property int index
                            objectName: "pane" + index
                            Layout.fillWidth: true
                            Layout.fillHeight: true
                            quadrantIndex: index
                            dropTarget: win.draggingTaskId !== "" && win.dragTargetQuadrant === index
                            tasks: backend.quadrants[index]
                            title: win.quadrantNames[index]
                            hint: win.quadrantHints[index]
                            ink: win.quadrantInks[index]
                            inks: win.quadrantInks
                            quadrantNames: win.quadrantNames
                            clock: win.clock
                            precise: win.active
                            onEdit: taskId => editor.openFor(taskId)
                            onInspect: taskId => taskDetailDialog.openFor(taskId)
                            onAddTask: q => win.openFullComposer(q)
                            onOpenMenu: (info, anchorItem, lx, ly) => taskActionMenu.openForTask(info, anchorItem, lx, ly)
                            onDragMoved: (taskId, taskTitle, src, lx, ly) => win.updateDrag(taskId, taskTitle, src, lx, ly)
                            onDragFinished: (taskId, src, lx, ly) => win.finishDrag(taskId, src, lx, ly)
                        }
                    }
                }

                // Shown when a live matrix search narrows the board to zero matches.
                Rectangle {
                    id: filteredEmptyBox
                    objectName: "matrixFilteredEmpty"
                    anchors.fill: parent
                    visible: backend.matrixSearch.trim() !== "" && (backend.matrixCaption.matchCount || 0) === 0
                    color: Qt.tint(theme.background, Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.04))
                    border.color: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.2)
                    radius: theme.radius

                    ColumnLayout {
                        anchors.centerIn: parent
                        width: Math.min(420, parent.width - 48)
                        spacing: 8

                        Label {
                            Layout.fillWidth: true
                            text: qsTr("No tasks match \"%1\"").arg(backend.matrixSearch.trim().slice(0, 60))
                            font.pixelSize: 16
                            font.bold: true
                            horizontalAlignment: Text.AlignHCenter
                            wrapMode: Text.Wrap
                        }
                        Label {
                            Layout.fillWidth: true
                            text: qsTr("Your tasks are still here — this view is just narrowed.")
                            color: win.muted
                            horizontalAlignment: Text.AlignHCenter
                            wrapMode: Text.Wrap
                        }
                        Chip {
                            objectName: "clearMatrixSearchBtn"
                            Layout.alignment: Qt.AlignHCenter
                            text: qsTr("Clear search")
                            on: false
                            onClicked: {
                                matrixSearchField.text = ""
                                backend.matrixSearch = ""
                                matrix.forceActiveFocus()
                            }
                        }
                    }
                }
            }

            ShelfPane {
                id: archivePane
                objectName: "archive"
                entries: backend.archived
                inks: win.quadrantInks
                title: qsTr("Archive")
                hint: backend.autoArchive
                          ? qsTr("Completed tasks come here by themselves after %Ln days", "", backend.archiveAfterDays)
                          : qsTr("Completed tasks, put away")
                emptyTitle: qsTr("Nothing archived yet")
                emptyBody: qsTr("Completed tasks you archive live here. A archives the one that is selected in the matrix.")
                onRestore: taskId => backend.restoreArchived(taskId)
                onRemoveForGood: (taskId, taskTitle) => confirmDialog.ask(
                    qsTr("Delete \"%1\" permanently?").arg(taskTitle), qsTr("This can't be undone."),
                    qsTr("Delete permanently"), () => backend.deleteArchived(taskId))
            }
            ShelfPane {
                id: trashPane
                objectName: "trash"
                entries: backend.trashed
                inks: win.quadrantInks
                countsDown: true
                title: qsTr("Trash")
                hint: qsTr("Deleted tasks, kept for 30 days")
                emptyTitle: qsTr("Trash is empty")
                emptyBody: qsTr("Deleted tasks stay here for 30 days, then they're gone.")
                actionLabel: qsTr("Empty the trash")
                onAction: win.emptyTrash()
                onRestore: taskId => backend.restoreTrashed(taskId)
                onRemoveForGood: (taskId, taskTitle) => confirmDialog.ask(
                    qsTr("Delete \"%1\" permanently?").arg(taskTitle), qsTr("This can't be undone."),
                    qsTr("Delete permanently"), () => backend.deleteTrashed(taskId))
            }
            // A smart view: its tasks in one list, each in its quadrant's
            // color.
            QuadrantPane {
                id: viewPane
                objectName: "viewPane"
                tasks: backend.viewTasks
                title: win.viewLabel(backend.viewId, backend.viewName)
                hint: qsTr("Smart view")
                ink: theme.accent
                inks: win.quadrantInks
                quadrantNames: win.quadrantNames
                emptyText: win.viewEmpty(backend.viewId)
                countsAll: true
                clock: win.clock
                precise: win.active
                onEdit: taskId => editor.openFor(taskId)
                onInspect: taskId => taskDetailDialog.openFor(taskId)
                onOpenMenu: (info, anchorItem, lx, ly) => taskActionMenu.openForTask(info, anchorItem, lx, ly)
            }
            SavedPane {
                id: savedPane
                objectName: "saved"
                entries: backend.saved
                inks: win.quadrantInks
                onEditNotes: (taskId, title, note) => savedNotesDialog.openFor(taskId, title, note)
                onReturnToMatrix: (taskId, title, quadrant, dueDate, dueTime) =>
                    savedReturnDialog.openFor(taskId, title, quadrant, dueDate, dueTime)
                onShareSaved: taskId => shareTaskDialog.openFor(taskId)
                onDeleteSaved: taskId => backend.remove(taskId)
            }
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 12

                Label {
                    id: notice
                    objectName: "notice"
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    maximumLineCount: 2
                    elide: Text.ElideRight
                    // The first run has nothing to show, so it says how to begin.
                    readonly property string resting: backend.taskCount === 0 ? qsTr("Press N to capture your first task") : ""
                    text: resting
                    color: win.muted
                    Timer {
                        id: noticeTimer
                        interval: 8000
                        onTriggered: {
                            win.noticeCanUndo = false
                            notice.text = Qt.binding(() => notice.resting)
                        }
                    }
                }
                Chip {
                    objectName: "noticeUndoBtn"
                    visible: noticeTimer.running && win.noticeCanUndo && backend.canUndo
                    text: qsTr("Undo")
                    on: false
                    onClicked: {
                        win.noticeCanUndo = false
                        backend.undo()
                        noticeTimer.stop()
                        notice.text = Qt.binding(() => notice.resting)
                    }
                }
                Label {
                    objectName: "busy"
                    visible: backend.busy
                    text: qsTr("Working…")
                    color: win.muted
                }
                Label {
                    visible: !backend.showCompleted
                    text: qsTr("Completed tasks are hidden")
                    color: win.muted
                }
                // How the sync is doing, once there is one. Settings says more.
                Label {
                    objectName: "syncWord"
                    visible: sync.signedIn || sync.asking || sync.health === "expired"
                    text: win.syncWord(translator.language)
                    color: sync.health === "ok" || sync.health === "offline" ? win.muted : (theme.colors.red || theme.accent)
                    MouseArea {
                        anchors.fill: parent
                        anchors.margins: -4
                        onClicked: settingsDialog.openAt("sync")
                    }
                }
                // The three views, with how much is in the two that put
                // things away. The one showing is in the foreground color.
                Repeater {
                    model: [
                        { view: 0, label: qsTr("Matrix") },
                        { view: 4, label: qsTr("Saved %1").arg(win.digits(backend.saved.totalCount, translator.language)) },
                        { view: 1, label: qsTr("Archive %1").arg(win.digits(backend.archived.count, translator.language)) },
                        { view: 2, label: qsTr("Trash %1").arg(win.digits(backend.trashed.count, translator.language)) },
                        { view: 3, label: qsTr("Views") }
                    ]
                    delegate: Label {
                        required property var modelData
                        objectName: "view" + modelData.view
                        text: modelData.label
                        color: win.mode === modelData.view ? theme.foreground : win.muted
                        font.bold: win.mode === modelData.view
                        MouseArea {
                            anchors.fill: parent
                            anchors.margins: -4
                            onClicked: parent.modelData.view === 3 ? viewMenu.open() : win.show(parent.modelData.view)
                        }
                    }
                }
                Label {
                    objectName: "dashboardLink"
                    text: qsTr("Dashboard")
                    color: dashboardDialog.opened ? theme.foreground : win.muted
                    font.bold: dashboardDialog.opened
                    MouseArea {
                        anchors.fill: parent
                        anchors.margins: -4
                        onClicked: dashboardDialog.open()
                    }
                }
                Label {
                    text: qsTr("? for shortcuts")
                    color: win.muted
                }
            }
        }

        // Floating drag card shown while dragging a task across quadrants.
        Rectangle {
            objectName: "dragPreview"
            visible: win.draggingTaskId !== ""
            z: 100
            x: Math.max(8, Math.min(matrix.width - width - 8, win.dragX + 12))
            y: Math.max(8, Math.min(matrix.height - height - 8, win.dragY - 16))
            width: Math.min(280, dragLabel.implicitWidth + 24)
            height: 32
            radius: Math.min(6, theme.radius + 2)
            color: theme.background
            border.width: 2
            border.color: win.dragTargetQuadrant >= 0 ? win.quadrantInks[win.dragTargetQuadrant] : theme.accent

            Label {
                id: dragLabel
                anchors.centerIn: parent
                width: parent.width - 16
                text: "⋮⋮ " + win.draggingTaskTitle
                font.pixelSize: 13
                font.bold: true
                elide: Text.ElideRight
            }
        }
    }

    Dialog {
        id: editor
        objectName: "editor"
        anchors.centerIn: Overlay.overlay
        // Two columns where there is room, and one that scrolls where not.
        width: Math.min(880, win.width - 48)
        height: Math.min(implicitHeight, win.height - 48)
        modal: true
        // Leaving goes through dismiss(), which asks before changes are lost.
        closePolicy: Popup.NoAutoClose
        readonly property bool creating: taskId === ""
        title: creating ? qsTr("New task") : qsTr("Edit task")
        Material.roundedScale: theme.radius
        // Material's own dialog background leaves the content see-through
        // with a custom window color.
        background: Rectangle {
            color: theme.background
            border.color: theme.colors.selection
            radius: theme.radius
        }
        property string taskId: ""
        property bool taskCompleted: false
        property string recurrence: "none"
        property int snoozeMinutes: -1
        property double initialSnoozedMs: 0
        // The draft as the editor opened on it, to tell whether it changed.
        property string loaded: ""
        // The question asked before changes are thrown away.
        property bool confirming: false
        property Item focusBefore: null
        readonly property bool wide: width >= 720

        // The reminder: minutes before the due time, or -1 for none.
        property int reminder: -1
        property var reminderOptions: []
        // The tasks this one waits for, each with its id, its title and
        // whether it is completed; and the titles of those that wait for it.
        // The minutes tracked on it so far, and whether it was ever timed.
        property int tracked: 0
        property bool timed: false
        // What the estimate comes to beside what was tracked. Takes the
        // language so it follows a switch of it.
        function trackedText(typed, language) {
            const estimate = /^[0-9]+$/.test(typed.trim()) ? parseInt(typed.trim()) : 0
            if (timed && estimate > 0)
                return qsTr("Tracked %1 of %2").arg(backend.formatMinutes(tracked, language))
                                               .arg(backend.formatMinutes(estimate, language))
            if (timed)
                return qsTr("Tracked %1").arg(backend.formatMinutes(tracked, language))
            return estimate >= 60 ? backend.formatMinutes(estimate, language) : ""
        }
        property var blockers: []
        property var blocking: []
        property int blockerChoice: 0
        function draft() {
            const rows = []
            for (let i = 0; i < subtasks.count; ++i) {
                const row = subtasks.get(i)
                rows.push({ id: row.subtaskId, title: row.title, completed: row.completed })
            }
            const out = { title: titleField.text, note: noteField.text, urgent: urgentBox.checked,
                          important: importantBox.checked, tags: tagsField.text, dueDate: dateField.text,
                          dueTime: timeField.text, reminder: reminder, recurrence: recurrence, subtasks: rows,
                          typedSubtask: subtaskField.text, blockers: blockers.map(blocker => blocker.id),
                          estimate: estimateField.text }
            if (snoozeMinutes >= 0)
                out.snoozeMinutes = snoozeMinutes
            return out
        }
        function populateEditor(task) {
            taskId = task.id || ""
            taskCompleted = Boolean(task.completed)
            titleField.text = task.title
            noteField.text = task.note
            urgentBox.checked = task.urgent
            importantBox.checked = task.important
            tagsField.text = task.tags
            dateField.text = task.dueDate
            timeField.text = task.dueTime
            recurrence = task.recurrence
            reminderOptions = task.reminderOptions
            reminder = task.reminder
            snoozeMinutes = -1
            initialSnoozedMs = task.snoozedUntilMs || 0
            subtasks.clear()
            for (const subtask of task.subtasks)
                subtasks.append({ subtaskId: subtask.id, title: subtask.title, completed: subtask.completed })
            subtaskField.text = ""
            blockers = task.blockers
            blocking = task.blocking
            estimateField.text = task.estimate
            tracked = task.tracked
            timed = task.timed
            blockerField.text = ""
            editorProblem.text = ""
            confirming = false
            loaded = JSON.stringify(draft())
            scroller.contentY = 0
            open()
        }
        function openFor(id) {
            const task = backend.task(id)
            if (task.id === undefined)
                return
            populateEditor(task)
        }
        function openCreate(captureText, quadrantOverride) {
            populateEditor(backend.blankTask(captureText || "", quadrantOverride === undefined ? -1 : quadrantOverride))
        }
        function save() {
            confirming = false
            editorProblem.text = creating ? backend.createTask(draft()) : backend.save(taskId, draft())
            if (editorProblem.text === "")
                close()
        }
        // Escape asks before it loses changes, and Escape again keeps editing.
        function leave() {
            if (confirming)
                keepEditing()
            else
                dismiss()
        }
        function dismiss() {
            if (JSON.stringify(draft()) === loaded) {
                close()
                return
            }
            focusBefore = win.activeFocusItem
            confirming = true
            keepButton.forceActiveFocus()
        }
        function keepEditing() {
            confirming = false
            if (focusBefore)
                focusBefore.forceActiveFocus()
        }
        function addSubtask() {
            const title = subtaskField.text.trim()
            if (title === "" || subtasks.count >= 50)
                return
            subtasks.append({ subtaskId: "", title: title, completed: false })
            subtaskField.text = ""
        }
        // The row goes, and its keys with it, so the keyboard is handed on
        // first: to the field a new subtask is typed in.
        function removeSubtask(row) {
            subtaskField.forceActiveFocus()
            subtasks.remove(row)
        }
        function addBlocker(choice) {
            if (!choice || choice.cycle || blockers.length >= 50)
                return
            blockers = blockers.concat([{ id: choice.id, title: choice.title, completed: choice.completed }])
            blockerField.text = ""
        }
        // As with a subtask, the keyboard is handed on before the row goes.
        function removeBlocker(row) {
            blockerField.forceActiveFocus()
            blockers = blockers.filter((blocker, index) => index !== row)
        }
        function moveSubtask(from, to) {
            if (to >= 0 && to < subtasks.count)
                subtasks.move(from, to, 1)
        }
        onOpened: titleField.forceActiveFocus()
        onClosed: matrix.forceActiveFocus()

        ListModel { id: subtasks }

        // In a window too short for the whole form, the field the keyboard
        // moves to is scrolled into view.
        Connections {
            target: win
            function onActiveFocusItemChanged() {
                const field = win.activeFocusItem
                let ancestor = field
                while (ancestor && ancestor !== form)
                    ancestor = ancestor.parent
                if (!editor.opened || !ancestor)
                    return
                const top = field.mapToItem(form, 0, 0).y
                if (top < scroller.contentY)
                    scroller.contentY = Math.max(0, top - 8)
                else if (top + field.height > scroller.contentY + scroller.height)
                    scroller.contentY = top + field.height - scroller.height + 8
            }
        }

        contentItem: Flickable {
            id: scroller
            implicitHeight: form.implicitHeight
            contentHeight: form.implicitHeight
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            Keys.onEscapePressed: editor.leave()
            // What a search for a blocker finds is listed under its field,
            // the last thing in the form: as the list comes and goes, the
            // view keeps to the end, so it is seen while the typing goes on.
            onContentHeightChanged: {
                if (editor.opened && blockerField.activeFocus)
                    contentY = Math.max(0, contentHeight - height)
            }

            Shortcut {
                sequences: ["Ctrl+Return", "Ctrl+Enter", "Ctrl+S"]
                enabled: editor.opened
                onActivated: editor.save()
            }
            ScrollBar.vertical: ScrollBar {
                parent: scroller.parent
                anchors.top: scroller.top
                anchors.bottom: scroller.bottom
                anchors.left: scroller.right
                anchors.leftMargin: 6
                policy: scroller.contentHeight > scroller.height ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff
            }

            GridLayout {
                id: form
                width: scroller.width
                columns: editor.wide ? 2 : 1
                columnSpacing: 28
                rowSpacing: 16
                uniformCellWidths: true
                // A popup is not an Item and doesn't inherit the window's
                // mirroring, so its content opts in.
                LayoutMirroring.enabled: win.rightToLeft
                LayoutMirroring.childrenInherit: true

                ColumnLayout {
                    Layout.fillWidth: true
                    Layout.alignment: Qt.AlignTop
                    // Room for the title's label, which sits on its top edge.
                    Layout.topMargin: 6
                    spacing: 12

                    TextField {
                        id: titleField
                        objectName: "editorTitle"
                        Layout.fillWidth: true
                        placeholderText: qsTr("Title")
                        maximumLength: 80
                        Material.roundedScale: theme.radius
                        onAccepted: editor.save()
                    }
                    TextArea {
                        id: noteField
                        objectName: "editorNote"
                        Layout.fillWidth: true
                        Layout.preferredHeight: 132
                        placeholderText: qsTr("Note")
                        wrapMode: TextEdit.Wrap
                        Material.roundedScale: theme.radius
                        // Tab moves on, as in every other field, rather
                        // than writing a tab into the note.
                        KeyNavigation.priority: KeyNavigation.BeforeItem
                        KeyNavigation.tab: urgentBox
                        KeyNavigation.backtab: titleField
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 16

                        CheckBox { id: urgentBox; objectName: "editorUrgent"; text: qsTr("Urgent") }
                        CheckBox { id: importantBox; objectName: "editorImportant"; text: qsTr("Important") }
                        Item { Layout.fillWidth: true }
                        Label {
                            readonly property int quadrant: urgentBox.checked ? (importantBox.checked ? 0 : 2)
                                                                              : (importantBox.checked ? 1 : 3)
                            text: win.quadrantNames[quadrant]
                            color: win.quadrantInks[quadrant]
                            font.bold: true
                        }
                    }
                    TextField {
                        id: tagsField
                        objectName: "editorTags"
                        Layout.fillWidth: true
                        placeholderText: qsTr("Tags, separated by commas")
                        Material.roundedScale: theme.radius
                        onAccepted: editor.save()
                    }
                    TextField {
                        id: estimateField
                        objectName: "editorEstimate"
                        Layout.fillWidth: true
                        Layout.topMargin: 4
                        placeholderText: qsTr("Estimate, in minutes")
                        maximumLength: 5
                        inputMethodHints: Qt.ImhDigitsOnly
                        Material.roundedScale: theme.radius
                        onAccepted: editor.save()
                    }
                    // What was tracked beside what was meant, in red once
                    // it is over.
                    Label {
                        objectName: "editorTracked"
                        Layout.fillWidth: true
                        visible: text !== ""
                        text: editor.trackedText(estimateField.text, translator.language)
                        color: editor.timed && /^[0-9]+$/.test(estimateField.text.trim())
                               && editor.tracked > parseInt(estimateField.text.trim())
                                   ? (theme.colors.red || theme.accent) : win.muted
                        font.pixelSize: 12
                        wrapMode: Text.Wrap
                    }
                }

                ColumnLayout {
                    Layout.fillWidth: true
                    Layout.alignment: Qt.AlignTop
                    Layout.topMargin: 6
                    spacing: 10

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 10

                        // Typed, as everything here is: year-month-day reads
                        // the same in every language. Up and Down step a day.
                        TextField {
                            id: dateField
                            objectName: "editorDate"
                            Layout.fillWidth: true
                            placeholderText: qsTr("Due date")
                            maximumLength: 10
                            Material.roundedScale: theme.radius
                            onAccepted: editor.save()
                            Keys.onUpPressed: text = backend.shiftDate(text, 1)
                            Keys.onDownPressed: text = backend.shiftDate(text, -1)
                        }
                        TextField {
                            id: timeField
                            objectName: "editorTime"
                            Layout.preferredWidth: 120
                            placeholderText: qsTr("Time")
                            maximumLength: 5
                            Material.roundedScale: theme.radius
                            onAccepted: editor.save()
                        }
                    }
                    // The date read back in full, or how to write one.
                    Label {
                        objectName: "editorDueHint"
                        Layout.fillWidth: true
                        readonly property string described: backend.describeDue(dateField.text, timeField.text,
                                                                                translator.language)
                        text: described !== "" ? described
                                               : qsTr("Write the date as year-month-day, like 2026-12-31, and the time on the 24-hour clock if it has one. Up and Down move the date a day.")
                        color: described !== "" ? theme.foreground : win.muted
                        font.pixelSize: 12
                        wrapMode: Text.Wrap
                    }
                    Label {
                        objectName: "editorEscalationHint"
                        Layout.fillWidth: true
                        readonly property int target: backend.editorEscalationTarget(
                            urgentBox.checked ? (importantBox.checked ? 0 : 2) : (importantBox.checked ? 1 : 3),
                            dateField.text, false, false)
                        visible: target >= 0
                        text: target >= 0 ? qsTr("Escalating: moves to %1 when marked urgent").arg(win.quadrantNames[target])
                                          : ""
                        color: target >= 0 ? win.quadrantInks[target] : win.muted
                        font.pixelSize: 12
                        font.bold: true
                        wrapMode: Text.Wrap
                    }
                    Flow {
                        Layout.fillWidth: true
                        spacing: 8

                        Chip {
                            objectName: "dueNone"
                            text: qsTr("No date")
                            on: dateField.text.trim() === ""
                            onClicked: {
                                dateField.text = ""
                                timeField.text = ""
                            }
                        }
                        Chip {
                            objectName: "dueToday"
                            text: qsTr("Today")
                            on: dateField.text.trim() === backend.duePresets[0]
                            onClicked: dateField.text = backend.duePresets[0]
                        }
                        Chip {
                            objectName: "dueThisWeek"
                            text: qsTr("This week")
                            on: dateField.text.trim() === backend.duePresets[1]
                            onClicked: dateField.text = backend.duePresets[1]
                        }
                        Chip {
                            objectName: "dueNextWeek"
                            text: qsTr("Next week")
                            on: dateField.text.trim() === backend.duePresets[2]
                            onClicked: dateField.text = backend.duePresets[2]
                        }
                    }

                    // A reminder needs a time to count back from, so it is
                    // offered once there is a date.
                    ComboBox {
                        id: reminderBox
                        objectName: "editorReminder"
                        Layout.fillWidth: true
                        Layout.topMargin: 4
                        visible: dateField.text.trim() !== ""
                        model: editor.reminderOptions
                        textRole: "label"
                        valueRole: "minutes"
                        displayText: backend.remindersOn ? qsTr("Reminder: %1").arg(currentText)
                                                         : qsTr("Reminder: %1 (reminders are off)").arg(currentText)
                        Material.roundedScale: theme.radius
                        // Follows the task when it is opened, and is the
                        // one to say when a choice is made.
                        readonly property int wanted: editor.reminder
                        function follow() { currentIndex = indexOfValue(editor.reminder) }
                        onWantedChanged: follow()
                        onModelChanged: follow()
                        onActivated: editor.reminder = currentValue
                    }

                    // Snooze presets inside the editor for existing incomplete tasks,
                    // matching the web EditDrawer's SnoozeField.
                    ColumnLayout {
                        Layout.fillWidth: true
                        Layout.topMargin: 4
                        visible: !editor.creating && !editor.taskCompleted && dateField.text.trim() !== ""
                        spacing: 6

                        Label {
                            text: qsTr("Snooze")
                            font.bold: true
                        }
                        Flow {
                            Layout.fillWidth: true
                            spacing: 6
                            Repeater {
                                model: backend.snoozeOptions(editor.taskId)
                                delegate: Chip {
                                    required property var modelData
                                    objectName: "editorSnooze-" + modelData.minutes
                                    text: modelData.label
                                    on: editor.snoozeMinutes === modelData.minutes
                                    onClicked: editor.snoozeMinutes =
                                        (editor.snoozeMinutes === modelData.minutes ? -1 : modelData.minutes)
                                }
                            }
                        }
                    }

                    Label {
                        Layout.topMargin: 8
                        text: qsTr("Repeats")
                        font.bold: true
                    }
                    Flow {
                        Layout.fillWidth: true
                        spacing: 8

                        Repeater {
                            model: [
                                { key: "none", label: qsTr("Never") },
                                { key: "daily", label: qsTr("Daily") },
                                { key: "weekly", label: qsTr("Weekly") },
                                { key: "monthly", label: qsTr("Monthly") }
                            ]
                            delegate: Chip {
                                required property var modelData
                                objectName: "repeat-" + modelData.key
                                text: modelData.label
                                on: editor.recurrence === modelData.key
                                onClicked: editor.recurrence = modelData.key
                            }
                        }
                    }

                    Label {
                        Layout.topMargin: 8
                        text: qsTr("Subtasks")
                        font.bold: true
                    }
                    // The buttons on each row are for the pointer; the
                    // keyboard works a row from its checkbox.
                    Repeater {
                        objectName: "editorSubtasks"
                        model: subtasks
                        delegate: RowLayout {
                            id: subtaskRow
                            required property int index
                            required property string title
                            required property bool completed
                            Layout.fillWidth: true
                            spacing: 0

                            CheckBox {
                                Layout.fillWidth: true
                                Layout.preferredHeight: 36
                                text: subtaskRow.title
                                checked: subtaskRow.completed
                                onToggled: subtasks.setProperty(subtaskRow.index, "completed", checked)
                                Keys.onPressed: event => {
                                    if (event.key === Qt.Key_Delete) {
                                        editor.removeSubtask(subtaskRow.index)
                                    } else if ((event.modifiers & Qt.AltModifier) && event.key === Qt.Key_Up) {
                                        editor.moveSubtask(subtaskRow.index, subtaskRow.index - 1)
                                    } else if ((event.modifiers & Qt.AltModifier) && event.key === Qt.Key_Down) {
                                        editor.moveSubtask(subtaskRow.index, subtaskRow.index + 1)
                                    } else {
                                        return
                                    }
                                    event.accepted = true
                                }
                            }
                            ToolButton {
                                Layout.preferredWidth: 32
                                Layout.preferredHeight: 36
                                text: "↑"
                                focusPolicy: Qt.NoFocus
                                enabled: subtaskRow.index > 0
                                Accessible.name: qsTr("Move up")
                                onClicked: editor.moveSubtask(subtaskRow.index, subtaskRow.index - 1)
                            }
                            ToolButton {
                                Layout.preferredWidth: 32
                                Layout.preferredHeight: 36
                                text: "↓"
                                focusPolicy: Qt.NoFocus
                                enabled: subtaskRow.index < subtasks.count - 1
                                Accessible.name: qsTr("Move down")
                                onClicked: editor.moveSubtask(subtaskRow.index, subtaskRow.index + 1)
                            }
                            ToolButton {
                                Layout.preferredWidth: 32
                                Layout.preferredHeight: 36
                                text: "×"
                                focusPolicy: Qt.NoFocus
                                Accessible.name: qsTr("Remove")
                                onClicked: subtasks.remove(subtaskRow.index)
                            }
                        }
                    }
                    TextField {
                        id: subtaskField
                        objectName: "editorSubtask"
                        Layout.fillWidth: true
                        Layout.topMargin: 4
                        visible: subtasks.count < 50
                        placeholderText: qsTr("Add a subtask")
                        maximumLength: 100
                        Material.roundedScale: theme.radius
                        onAccepted: editor.addSubtask()
                    }
                    Label {
                        Layout.fillWidth: true
                        text: subtasks.count >= 50 ? qsTr("A task can have 50 subtasks at most")
                                                   : qsTr("Enter adds it. On a subtask, Alt+Up and Alt+Down move it and Delete removes it.")
                        color: win.muted
                        font.pixelSize: 12
                        wrapMode: Text.Wrap
                    }

                    Label {
                        Layout.topMargin: 8
                        text: qsTr("Blocked by")
                        font.bold: true
                    }
                    // The tasks this one waits for. A completed one is
                    // struck through: it holds nothing up any more.
                    Repeater {
                        objectName: "editorBlockers"
                        model: editor.blockers
                        delegate: RowLayout {
                            id: blockerRow
                            required property int index
                            required property var modelData
                            Layout.fillWidth: true
                            spacing: 0

                            ItemDelegate {
                                objectName: "blocker-" + blockerRow.index
                                Layout.fillWidth: true
                                Layout.preferredHeight: 36
                                text: blockerRow.modelData.title
                                font.strikeout: blockerRow.modelData.completed
                                opacity: blockerRow.modelData.completed ? 0.6 : 1
                                Keys.onDeletePressed: editor.removeBlocker(blockerRow.index)
                            }
                            ToolButton {
                                Layout.preferredWidth: 32
                                Layout.preferredHeight: 36
                                text: "×"
                                focusPolicy: Qt.NoFocus
                                Accessible.name: qsTr("Remove")
                                onClicked: editor.removeBlocker(blockerRow.index)
                            }
                        }
                    }
                    TextField {
                        id: blockerField
                        objectName: "editorBlocker"
                        Layout.fillWidth: true
                        Layout.topMargin: 4
                        visible: editor.blockers.length < 50
                        placeholderText: qsTr("Search tasks to add")
                        maximumLength: 80
                        Material.roundedScale: theme.radius
                        // What the typing finds, less the tasks already picked.
                        readonly property var choices: backend.blockerChoices(
                            editor.taskId, editor.blockers.map(blocker => blocker.id), text)
                        onChoicesChanged: editor.blockerChoice = 0
                        Keys.onDownPressed: editor.blockerChoice = Math.min(editor.blockerChoice + 1, choices.length - 1)
                        Keys.onUpPressed: editor.blockerChoice = Math.max(editor.blockerChoice - 1, 0)
                        onAccepted: editor.addBlocker(choices[editor.blockerChoice])
                    }
                    Repeater {
                        objectName: "editorBlockerChoices"
                        model: blockerField.choices
                        delegate: ItemDelegate {
                            id: choiceRow
                            required property int index
                            required property var modelData
                            objectName: "blockerChoice-" + index
                            Layout.fillWidth: true
                            Layout.preferredHeight: 36
                            focusPolicy: Qt.NoFocus
                            // One that already waits for this task, straight
                            // or through others, is shown and cannot be picked.
                            enabled: !modelData.cycle
                            highlighted: index === editor.blockerChoice
                            onClicked: editor.addBlocker(modelData)
                            contentItem: RowLayout {
                                spacing: 8
                                Label {
                                    Layout.fillWidth: true
                                    text: choiceRow.modelData.title
                                    font.strikeout: choiceRow.modelData.completed
                                    elide: Text.ElideRight
                                }
                                Label {
                                    visible: choiceRow.modelData.cycle
                                    text: qsTr("Would create a cycle")
                                    color: win.muted
                                    font.pixelSize: 12
                                }
                            }
                        }
                    }
                    Label {
                        Layout.fillWidth: true
                        text: editor.blockers.length >= 50
                                  ? qsTr("A task can be blocked by 50 others at most")
                                  : qsTr("Type to find a task; Up and Down choose, and Enter adds it. On a blocker, Delete removes it.")
                        color: win.muted
                        font.pixelSize: 12
                        wrapMode: Text.Wrap
                    }
                    Label {
                        objectName: "editorBlocking"
                        Layout.fillWidth: true
                        Layout.topMargin: 4
                        visible: editor.blocking.length > 0
                        text: qsTr("Blocking: %1").arg(editor.blocking.join(", "))
                        wrapMode: Text.Wrap
                    }
                }
            }
        }

        footer: Item {
            implicitHeight: closing.implicitHeight + 20
            Keys.onEscapePressed: editor.leave()

            ColumnLayout {
                id: closing
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: parent.top
                anchors.leftMargin: 24
                anchors.rightMargin: 24
                spacing: 8
                LayoutMirroring.enabled: win.rightToLeft
                LayoutMirroring.childrenInherit: true

                Label {
                    id: editorProblem
                    objectName: "editorProblem"
                    Layout.fillWidth: true
                    visible: text !== ""
                    color: theme.colors.red || theme.accent
                    wrapMode: Text.Wrap
                }
                RowLayout {
                    Layout.fillWidth: true
                    visible: !editor.confirming
                    spacing: 8

                    Button {
                        objectName: "editorDelete"
                        visible: !editor.creating
                        text: qsTr("Delete")
                        flat: true
                        Material.foreground: theme.colors.red || theme.accent
                        Material.roundedScale: theme.radius
                        onClicked: {
                            const id = editor.taskId
                            editor.close()
                            backend.remove(id)
                        }
                    }
                    Item { Layout.fillWidth: true }
                    Button {
                        text: qsTr("Cancel")
                        flat: true
                        Material.roundedScale: theme.radius
                        onClicked: editor.dismiss()
                    }
                    AccentButton {
                        id: saveButton
                        objectName: "editorSave"
                        text: editor.creating ? qsTr("Add task") : qsTr("Save")
                        onClicked: editor.save()
                    }
                }
                // Leaving with changes asks first. Keeping them is the answer
                // the keyboard starts on, and the one Escape gives.
                RowLayout {
                    objectName: "editorConfirm"
                    Layout.fillWidth: true
                    visible: editor.confirming
                    spacing: 8

                    Label {
                        Layout.fillWidth: true
                        text: qsTr("Discard your changes to this task?")
                        wrapMode: Text.Wrap
                    }
                    Button {
                        objectName: "editorDiscard"
                        text: qsTr("Discard")
                        flat: true
                        Material.roundedScale: theme.radius
                        onClicked: editor.close()
                    }
                    AccentButton {
                        id: keepButton
                        objectName: "editorKeep"
                        text: qsTr("Keep editing")
                        onClicked: editor.keepEditing()
                    }
                }
            }
        }
    }

    // A backup that has been read waits here for the choice. Closing the
    // dialog any other way cancels, which changes nothing.
    Dialog {
        id: importDialog
        objectName: "importDialog"
        anchors.centerIn: Overlay.overlay
        modal: true
        title: qsTr("Import a backup")
        Material.roundedScale: theme.radius
        background: Rectangle {
            color: theme.background
            border.color: theme.colors.selection
            radius: theme.radius
        }
        readonly property var pending: backend.pendingImport
        onClosed: {
            backend.cancelImport()
            matrix.forceActiveFocus()
        }

        ColumnLayout {
            implicitWidth: 480
            spacing: 10
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            Label {
                objectName: "importFile"
                Layout.fillWidth: true
                text: importDialog.pending.file || ""
                font.bold: true
                elide: Text.ElideMiddle
            }
            Label {
                objectName: "importCount"
                Layout.fillWidth: true
                text: qsTr("%Ln tasks in this file.", "", importDialog.pending.tasks || 0)
                wrapMode: Text.Wrap
            }
            Label {
                Layout.fillWidth: true
                visible: (importDialog.pending.skipped || 0) > 0
                text: qsTr("%Ln rows cannot be read and will be left out.", "", importDialog.pending.skipped || 0)
                wrapMode: Text.Wrap
            }
            Label {
                Layout.fillWidth: true
                visible: (importDialog.pending.views || 0) > 0
                text: qsTr("%Ln smart views come with them.", "", importDialog.pending.views || 0)
                wrapMode: Text.Wrap
            }
            Label {
                Layout.fillWidth: true
                Layout.topMargin: 6
                text: qsTr("Merge adds them beside the tasks you have.")
                wrapMode: Text.Wrap
            }
            Label {
                objectName: "importSettingsNote"
                Layout.fillWidth: true
                visible: importDialog.pending.settings === true && importDialog.pending.replaceRefused !== true
                text: qsTr("Replace also takes its settings; Merge keeps the ones here.")
                wrapMode: Text.Wrap
            }
            Label {
                objectName: "importReplaceNote"
                Layout.fillWidth: true
                text: sync.e2eePaused
                      ? qsTr("Unlock your encryption vault before using Replace, or use Merge instead.")
                      : importDialog.pending.replaceRefused === true
                        ? qsTr("Replace is not offered: nothing in this file can be restored.")
                        : qsTr("Replace makes this app match the file. %Ln tasks that are here and not in it will be removed.",
                               "", importDialog.pending.removes || 0)
                color: (sync.e2eePaused || (importDialog.pending.removes || 0) > 0) ? (theme.colors.red || theme.accent) : theme.foreground
                wrapMode: Text.Wrap
            }
            RowLayout {
                Layout.fillWidth: true
                Layout.topMargin: 6
                spacing: 8

                Item { Layout.fillWidth: true }
                Button {
                    text: qsTr("Cancel")
                    flat: true
                    Material.roundedScale: theme.radius
                    onClicked: importDialog.close()
                }
                Button {
                    objectName: "importReplace"
                    text: qsTr("Replace")
                    flat: true
                    enabled: importDialog.pending.replaceRefused !== true && !sync.e2eePaused
                    Material.roundedScale: theme.radius
                    onClicked: backend.applyImport(true)
                }
                AccentButton {
                    id: mergeButton
                    objectName: "importMerge"
                    text: qsTr("Merge")
                    onClicked: backend.applyImport(false)
                }
            }
        }
    }

    // Asked before anything is deleted for good. Cancel has the keyboard,
    // and closing the dialog any other way cancels too.
    Dialog {
        id: confirmDialog
        objectName: "confirm"
        anchors.centerIn: Overlay.overlay
        modal: true
        Material.roundedScale: theme.radius
        background: Rectangle {
            color: theme.background
            border.color: theme.colors.selection
            radius: theme.radius
        }
        property string question: ""
        property string consequence: ""
        property string actionLabel: ""
        property var then: null
        property bool offerExport: false
        property bool exportFirst: false
        property bool hasExported: false

        function ask(what, cost, label, action, withExportGate) {
            question = what
            consequence = cost
            actionLabel = label
            then = action
            offerExport = Boolean(withExportGate)
            exportFirst = false
            hasExported = false
            exportFirstBox.checked = false
            open()
        }
        function go() {
            if (offerExport && exportFirst && !hasExported)
                return
            const action = then
            close()
            if (action)
                action()
        }
        onOpened: cancelButton.forceActiveFocus()
        onClosed: {
            then = null
            if (syncHistoryDialog.opened)
                syncHistoryDialog.focusReturn()
            else if (settingsDialog.opened)
                settingsDone.forceActiveFocus()
            else
                matrix.forceActiveFocus()
        }

        ColumnLayout {
            implicitWidth: 440
            spacing: 10
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            Label {
                objectName: "confirmQuestion"
                Layout.fillWidth: true
                text: confirmDialog.question
                font.bold: true
                wrapMode: Text.Wrap
            }
            Label {
                Layout.fillWidth: true
                text: confirmDialog.consequence
                wrapMode: Text.Wrap
            }
            RowLayout {
                Layout.fillWidth: true
                visible: confirmDialog.offerExport
                spacing: 8

                CheckBox {
                    id: exportFirstBox
                    objectName: "confirmExportFirst"
                    text: qsTr("Export my data first (recommended)")
                    onToggled: {
                        confirmDialog.exportFirst = checked
                        if (!checked)
                            confirmDialog.hasExported = false
                    }
                }
                Item { Layout.fillWidth: true }
                Chip {
                    objectName: "confirmExportNow"
                    visible: confirmDialog.exportFirst && !confirmDialog.hasExported
                    text: qsTr("Export now")
                    on: false
                    onClicked: win.startExport()
                }
                Label {
                    objectName: "confirmExportedOk"
                    visible: confirmDialog.exportFirst && confirmDialog.hasExported
                    text: qsTr("Exported successfully")
                    color: theme.colors.green || theme.accent
                    font.pixelSize: 12
                }
            }
            RowLayout {
                Layout.fillWidth: true
                Layout.topMargin: 6
                spacing: 8

                Item { Layout.fillWidth: true }
                Button {
                    objectName: "confirmGo"
                    text: confirmDialog.actionLabel
                    flat: true
                    enabled: !confirmDialog.offerExport || !confirmDialog.exportFirst || confirmDialog.hasExported
                    Material.foreground: theme.colors.red || theme.accent
                    Material.roundedScale: theme.radius
                    onClicked: confirmDialog.go()
                }
                AccentButton {
                    id: cancelButton
                    objectName: "confirmCancel"
                    text: qsTr("Cancel")
                    onClicked: confirmDialog.close()
                }
            }
        }
    }

    // A sign-in to another account than the tasks here were synced with.
    // Nothing syncs until it is answered. Cancel has the keyboard, and
    // closing the dialog any other way cancels too, which signs out again
    // and changes nothing.
    Dialog {
        id: accountDialog
        objectName: "account"
        anchors.centerIn: Overlay.overlay
        width: Math.min(520, win.width - 48)
        modal: true
        focus: true
        Material.roundedScale: theme.radius
        background: Rectangle {
            color: theme.background
            border.color: theme.colors.selection
            radius: theme.radius
        }
        function choose(choice) {
            sync.answer(choice)
            close()
        }
        onOpened: accountCancel.forceActiveFocus()
        onClosed: {
            if (sync.asking)
                sync.answer("cancel")
            // Back to where the sign-in was started from, when that is
            // still open.
            if (settingsDialog.opened)
                settingsDialog.focusSync()
            else
                matrix.forceActiveFocus()
        }

        ColumnLayout {
            anchors.fill: parent
            spacing: 10
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            Label {
                objectName: "accountQuestion"
                Layout.fillWidth: true
                text: qsTr("Different account")
                font.bold: true
                wrapMode: Text.Wrap
            }
            Label {
                Layout.fillWidth: true
                text: sync.email !== ""
                          ? qsTr("You signed in as %1, and the tasks on this device were synced with another account.").arg(sync.email)
                          : qsTr("The tasks on this device were synced with another account.")
                wrapMode: Text.Wrap
            }
            Label {
                Layout.fillWidth: true
                text: qsTr("Keeping them sends the %Ln tasks here to this account too. Starting fresh erases them from this device, with its archive and its trash.",
                           "", sync.localTasks)
                color: win.muted
                wrapMode: Text.Wrap
            }
            Flow {
                Layout.fillWidth: true
                Layout.topMargin: 6
                spacing: 8
                layoutDirection: win.rightToLeft ? Qt.LeftToRight : Qt.RightToLeft

                AccentButton {
                    id: accountCancel
                    objectName: "accountCancel"
                    text: qsTr("Cancel")
                    onClicked: accountDialog.close()
                }
                Button {
                    objectName: "accountKeep"
                    text: qsTr("Keep my tasks")
                    flat: true
                    Material.roundedScale: theme.radius
                    onClicked: accountDialog.choose("keep")
                }
                Button {
                    objectName: "accountFresh"
                    text: qsTr("Start fresh")
                    flat: true
                    Material.foreground: theme.colors.red || theme.accent
                    Material.roundedScale: theme.radius
                    onClicked: accountDialog.choose("fresh")
                }
            }
        }
    }
    // The question is put as soon as there is one, over whatever is open:
    // at the start, for a sign-in kept from before, or when the browser
    // comes back.
    Connections {
        target: sync
        function onChanged() {
            if (sync.asking && !accountDialog.opened)
                accountDialog.open()
            else if (!sync.asking && accountDialog.opened)
                accountDialog.close()
            if (deleteAccountDialog.opened && !sync.deletingAccount && sync.deletionProblem !== "")
                deleteAccountDialog.close()
        }
        function onAccountDeleted(erasedLocal) {
            if (deleteAccountDialog.opened)
                deleteAccountDialog.close()
            win.noticeCanUndo = false
            notice.text = erasedLocal ? qsTr("Account and local data deleted.")
                                      : qsTr("Account deleted. Your tasks stay on this device.")
            noticeTimer.restart()
        }
        function onEverywhereSignOutFinished(signedOut, otherSessionsEnded) {
            win.noticeCanUndo = false
            if (!signedOut) {
                notice.text = qsTr("Couldn't sign out of all devices. Check your connection and try again.")
            } else if (otherSessionsEnded) {
                notice.text = qsTr("Signed out of all devices.")
            } else {
                notice.text = qsTr("Signed out on this device. This server can't end your other sessions.")
            }
            noticeTimer.restart()
        }
    }

    // Confirmation before permanently deleting the synced cloud account
    // and every task on the server. Local data stays untouched unless the
    // user asks to erase it too, and only after the remote delete finishes.
    Dialog {
        id: deleteAccountDialog
        objectName: "deleteAccount"
        anchors.centerIn: Overlay.overlay
        width: Math.min(480, win.width - 48)
        modal: true
        focus: true
        closePolicy: sync.deletingAccount ? Popup.NoAutoClose : (Popup.CloseOnEscape | Popup.CloseOnPressOutside)
        title: qsTr("Delete account?")
        Material.roundedScale: theme.radius
        background: Rectangle {
            color: theme.background
            border.color: theme.colors.selection
            radius: theme.radius
        }
        property bool exportFirst: false
        property bool hasExported: false
        onAboutToShow: {
            eraseLocalBox.checked = false
            exportFirst = false
            hasExported = false
            deleteExportFirstBox.checked = false
        }
        onOpened: deleteAccountCancel.forceActiveFocus()
        onClosed: {
            if (settingsDialog.opened)
                settingsDialog.focusSync()
            else
                matrix.forceActiveFocus()
        }

        ColumnLayout {
            anchors.fill: parent
            spacing: 10
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            Label {
                Layout.fillWidth: true
                text: qsTr("This permanently deletes your account and every task synced to it. This can't be undone.")
                wrapMode: Text.Wrap
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: 8

                CheckBox {
                    id: deleteExportFirstBox
                    objectName: "deleteAccountExportFirst"
                    enabled: !sync.deletingAccount
                    text: qsTr("Export my tasks first (recommended)")
                    onToggled: {
                        deleteAccountDialog.exportFirst = checked
                        if (!checked)
                            deleteAccountDialog.hasExported = false
                    }
                }
                Item { Layout.fillWidth: true }
                Chip {
                    objectName: "deleteAccountExportNow"
                    visible: deleteAccountDialog.exportFirst && !deleteAccountDialog.hasExported
                    enabled: !sync.deletingAccount
                    text: qsTr("Export now")
                    on: false
                    onClicked: win.startExport()
                }
                Label {
                    objectName: "deleteAccountExportedOk"
                    visible: deleteAccountDialog.exportFirst && deleteAccountDialog.hasExported
                    text: qsTr("Exported successfully")
                    color: theme.colors.green || theme.accent
                    font.pixelSize: 12
                }
            }
            CheckBox {
                id: eraseLocalBox
                objectName: "deleteAccountEraseLocal"
                enabled: !sync.deletingAccount
                text: qsTr("Also erase tasks and views on this device")
            }
            Label {
                Layout.fillWidth: true
                visible: eraseLocalBox.checked
                text: qsTr("Your tasks, archive, trash, smart views and sync history on this device will be erased.")
                color: theme.colors.red || theme.accent
                font.pixelSize: 12
                wrapMode: Text.Wrap
            }
            RowLayout {
                Layout.fillWidth: true
                Layout.topMargin: 6
                spacing: 8

                Item { Layout.fillWidth: true }
                Button {
                    objectName: "deleteAccountGo"
                    text: sync.deletingAccount ? qsTr("Deleting…") : qsTr("Delete account")
                    flat: true
                    enabled: !sync.deletingAccount && (!deleteAccountDialog.exportFirst || deleteAccountDialog.hasExported)
                    Material.foreground: theme.colors.red || theme.accent
                    Material.roundedScale: theme.radius
                    onClicked: sync.deleteAccount(eraseLocalBox.checked)
                }
                AccentButton {
                    id: deleteAccountCancel
                    objectName: "deleteAccountCancel"
                    text: qsTr("Cancel")
                    enabled: !sync.deletingAccount
                    onClicked: deleteAccountDialog.close()
                }
            }
        }
    }

    Connections {
        target: sync
        function onE2eeNotice(message) {
            win.noticeCanUndo = false
            notice.text = message
            noticeTimer.restart()
        }
        function onChanged() {
            if (sync.e2eeRecoveryKey !== "" && !e2eeRecoveryDialog.opened)
                e2eeRecoveryDialog.open()
        }
    }

    Dialog {
        id: e2eeDialog
        objectName: "e2eeDialog"
        anchors.centerIn: Overlay.overlay
        width: Math.min(480, win.width - 48)
        modal: true
        focus: true
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
        property string action: ""
        property bool useRecovery: false
        title: action === "enable" ? qsTr("Enable encryption…")
             : action === "unlock" ? qsTr("Unlock vault…")
             : action === "resume" ? qsTr("Resume migration…")
             : action === "change" ? qsTr("Change passphrase…")
             : action === "forgot" ? qsTr("Forgot passphrase? Reset on this device…")
             : action === "rotate" ? qsTr("Rotate encryption key…")
             : action === "reset" ? qsTr("Reset vault…")
             : qsTr("Confirm reset & unlock…")
        Material.roundedScale: theme.radius
        background: Rectangle {
            color: theme.background
            border.color: theme.colors.selection
            radius: theme.radius
        }
        function openAction(kind) {
            action = kind
            useRecovery = false
            e2eeCurrentField.text = ""
            e2eePrimaryField.text = ""
            e2eeConfirmField.text = ""
            e2eeRevokeOthersBox.checked = true
            open()
        }
        readonly property bool isCredentialMode: action === "unlock" || action === "resume" || action === "ack"
        readonly property bool isNewPassMode: action === "enable" || action === "change" || action === "forgot"
                                              || action === "rotate" || action === "reset"
        readonly property bool canSubmit: {
            if (isCredentialMode)
                return action === "resume" || e2eePrimaryField.text.trim().length > 0
            if (action === "change")
                return e2eeCurrentField.text.length > 0 && e2eePrimaryField.text.length >= 12
                       && e2eePrimaryField.text === e2eeConfirmField.text
            return e2eePrimaryField.text.length >= 12 && e2eePrimaryField.text === e2eeConfirmField.text
        }
        onOpened: (action === "change" ? e2eeCurrentField : e2eePrimaryField).forceActiveFocus()
        onClosed: settingsDialog.opened ? settingsDialog.focusSync() : matrix.forceActiveFocus()

        ColumnLayout {
            anchors.fill: parent
            spacing: 10
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            Label {
                Layout.fillWidth: true
                visible: e2eeDialog.action === "reset"
                text: qsTr("This permanently deletes all encrypted tasks on the server and creates a brand-new vault.")
                color: theme.colors.red || theme.accent
                font.pixelSize: 12
                wrapMode: Text.Wrap
            }
            Chip {
                visible: e2eeDialog.isCredentialMode
                text: e2eeDialog.useRecovery ? qsTr("Use passphrase instead") : qsTr("Use Recovery Key instead")
                on: false
                onClicked: {
                    e2eeDialog.useRecovery = !e2eeDialog.useRecovery
                    e2eePrimaryField.text = ""
                }
            }
            TextField {
                id: e2eeCurrentField
                Layout.fillWidth: true
                visible: e2eeDialog.action === "change"
                placeholderText: qsTr("Current passphrase")
                echoMode: TextInput.Password
            }
            TextField {
                id: e2eePrimaryField
                Layout.fillWidth: true
                placeholderText: e2eeDialog.isCredentialMode
                                 ? (e2eeDialog.useRecovery ? qsTr("Recovery Key (GSD1-…)") : qsTr("Passphrase (12+ characters)"))
                                 : (e2eeDialog.action === "change" || e2eeDialog.action === "forgot" || e2eeDialog.action === "rotate"
                                    ? qsTr("New passphrase (12+ characters)")
                                    : qsTr("Passphrase (12+ characters)"))
                echoMode: e2eeDialog.isCredentialMode && e2eeDialog.useRecovery ? TextInput.Normal : TextInput.Password
            }
            TextField {
                id: e2eeConfirmField
                Layout.fillWidth: true
                visible: e2eeDialog.isNewPassMode
                placeholderText: qsTr("Confirm passphrase")
                echoMode: TextInput.Password
            }
            CheckBox {
                id: e2eeRevokeOthersBox
                visible: e2eeDialog.action === "rotate"
                checked: true
                text: qsTr("Sign out other devices after rotation")
            }
            RowLayout {
                Layout.fillWidth: true
                Layout.topMargin: 4
                spacing: 8

                Item { Layout.fillWidth: true }
                Button {
                    text: qsTr("Cancel")
                    flat: true
                    Material.roundedScale: theme.radius
                    onClicked: e2eeDialog.close()
                }
                AccentButton {
                    text: qsTr("Continue")
                    enabled: e2eeDialog.canSubmit && !sync.e2eeBusy
                    onClicked: {
                        const a = e2eeDialog.action
                        const cur = e2eeCurrentField.text
                        const pri = e2eePrimaryField.text
                        const rec = e2eeDialog.useRecovery
                        const rev = e2eeRevokeOthersBox.checked
                        e2eeDialog.close()
                        if (a === "enable") sync.e2eeEnable(pri)
                        else if (a === "unlock") sync.e2eeUnlock(rec ? "" : pri, rec ? pri.trim() : "")
                        else if (a === "resume") sync.e2eeResumeMigration(rec ? "" : pri, rec ? pri.trim() : "")
                        else if (a === "change") sync.e2eeChangePassphrase(cur, pri)
                        else if (a === "forgot") sync.e2eeResetPassphraseOnDevice(pri)
                        else if (a === "rotate") sync.e2eeRotateDek(pri, rev)
                        else if (a === "reset") sync.e2eeResetVault(pri)
                        else if (a === "ack") sync.e2eeAcknowledgeVaultChanged(rec ? "" : pri, rec ? pri.trim() : "")
                    }
                }
            }
        }
    }

    Dialog {
        id: e2eeRecoveryDialog
        objectName: "e2eeRecoveryDialog"
        anchors.centerIn: Overlay.overlay
        width: Math.min(520, win.width - 48)
        modal: true
        focus: true
        closePolicy: Popup.NoAutoClose
        title: qsTr("Save your Recovery Key")
        Material.roundedScale: theme.radius
        background: Rectangle {
            color: theme.background
            border.color: theme.colors.selection
            radius: theme.radius
        }
        onClosed: settingsDialog.opened ? settingsDialog.focusSync() : matrix.forceActiveFocus()

        ColumnLayout {
            anchors.fill: parent
            spacing: 10
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            Label {
                Layout.fillWidth: true
                text: qsTr("Store this 56-character Recovery Key somewhere safe. It is the only way to unlock your vault on a new device if you forget your passphrase.")
                wrapMode: Text.Wrap
            }
            TextArea {
                Layout.fillWidth: true
                readOnly: true
                selectByMouse: true
                wrapMode: TextEdit.WrapAnywhere
                font.family: "monospace"
                text: sync.e2eeRecoveryKey
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                Item { Layout.fillWidth: true }
                Chip {
                    text: qsTr("Copy Recovery Key")
                    on: false
                    onClicked: {
                        sync.e2eeCopyRecoveryKey()
                        win.noticeCanUndo = false
                        notice.text = qsTr("Recovery Key copied to the clipboard.")
                        noticeTimer.restart()
                    }
                }
                AccentButton {
                    text: qsTr("I saved it")
                    onClicked: {
                        sync.e2eeDismissRecoveryKey()
                        e2eeRecoveryDialog.close()
                    }
                }
            }
        }
    }

    // Recent sync runs and summary totals across all recorded runs.
    Dialog {
        id: syncHistoryDialog
        objectName: "syncHistory"
        anchors.centerIn: Overlay.overlay
        width: Math.min(560, win.width - 48)
        height: Math.min(implicitHeight, win.height - 48)
        modal: true
        focus: true
        title: qsTr("Sync history")
        Material.roundedScale: theme.radius
        background: Rectangle {
            color: theme.background
            border.color: theme.colors.selection
            radius: theme.radius
        }
        function whenText(ms, language) {
            const when = new Date(ms)
            const today = when.toDateString() === new Date().toDateString()
            return "\u2068" + (today ? when.toLocaleTimeString(Qt.locale(), Locale.ShortFormat)
                                      : when.toLocaleString(Qt.locale(), Locale.ShortFormat)) + "\u2069"
        }
        function statusLabel(status) {
            if (status === "error")
                return qsTr("Failed")
            if (status === "partial")
                return qsTr("Partial")
            return qsTr("Synced")
        }
        function statusColor(status) {
            if (status === "error")
                return theme.colors.red || theme.accent
            if (status === "partial")
                return theme.colors.yellow || theme.accent
            return theme.foreground
        }
        function detailText(entry, language) {
            const parts = [
                entry.triggeredBy === "user" ? qsTr("Manual") : qsTr("Auto"),
                qsTr("%1 pushed").arg(win.digits(entry.pushed, language)),
                qsTr("%1 pulled").arg(win.digits(entry.pulled, language))
            ]
            if (entry.conflicts > 0)
                parts.push(qsTr("%Ln conflicts resolved", "", entry.conflicts))
            if (entry.failed > 0)
                parts.push(qsTr("%Ln failed", "", entry.failed))
            parts.push(qsTr("%1 ms").arg(win.digits(entry.durationMs, language)))
            return parts.join(" · ")
        }
        function focusReturn() {
            if (sync.history.length > 0)
                historyList.forceActiveFocus()
            else
                historyDone.forceActiveFocus()
        }
        onOpened: focusReturn()
        onClosed: {
            if (settingsDialog.opened)
                settingsDialog.focusSync()
            else
                matrix.forceActiveFocus()
        }

        ColumnLayout {
            anchors.fill: parent
            spacing: 10
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            ColumnLayout {
                Layout.fillWidth: true
                Layout.topMargin: 12
                Layout.bottomMargin: 12
                visible: sync.history.length === 0
                spacing: 6

                Label {
                    objectName: "syncHistoryEmpty"
                    Layout.fillWidth: true
                    text: qsTr("No sync history yet.")
                    font.bold: true
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.Wrap
                }
                Label {
                    Layout.fillWidth: true
                    text: qsTr("Each sync run is recorded here once you sign in.")
                    color: win.muted
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.Wrap
                }
            }

            GridLayout {
                Layout.fillWidth: true
                visible: sync.history.length > 0
                columns: 4
                columnSpacing: 12
                rowSpacing: 2

                Repeater {
                    model: [
                        { name: "historyTotal", label: qsTr("Total syncs"), value: sync.historyStats.totalSyncs || 0 },
                        { name: "historySuccessful", label: qsTr("Successful"), value: sync.historyStats.successful || 0 },
                        { name: "historyPushed", label: qsTr("Pushed"), value: sync.historyStats.pushed || 0 },
                        { name: "historyPulled", label: qsTr("Pulled"), value: sync.historyStats.pulled || 0 }
                    ]
                    delegate: ColumnLayout {
                        required property var modelData
                        Layout.fillWidth: true
                        spacing: 2

                        Label {
                            Layout.fillWidth: true
                            text: modelData.label
                            color: win.muted
                            font.pixelSize: 12
                            elide: Text.ElideRight
                        }
                        Label {
                            objectName: modelData.name
                            Layout.fillWidth: true
                            text: win.digits(modelData.value, translator.language)
                            font.pixelSize: 16
                            font.bold: true
                        }
                    }
                }
            }

            ListView {
                id: historyList
                objectName: "syncHistoryList"
                Layout.fillWidth: true
                Layout.preferredHeight: visible ? Math.min(Math.max(contentHeight, 60), Math.max(120, win.height - 260)) : 0
                visible: sync.history.length > 0
                model: sync.history
                clip: true
                spacing: 4
                boundsBehavior: Flickable.StopAtBounds
                keyNavigationEnabled: true
                Keys.onPressed: event => {
                    if (event.key === Qt.Key_J) {
                        incrementCurrentIndex()
                        event.accepted = true
                    } else if (event.key === Qt.Key_K) {
                        decrementCurrentIndex()
                        event.accepted = true
                    }
                }
                delegate: Rectangle {
                    id: historyRow
                    required property int index
                    required property var modelData
                    objectName: "historyRow-" + index
                    width: ListView.view.width
                    height: historyRowContent.implicitHeight + 14
                    radius: Math.min(4, theme.radius)
                    color: ListView.isCurrentItem
                               ? Qt.tint(theme.background, Qt.rgba(theme.foreground.r, theme.foreground.g,
                                                                   theme.foreground.b, 0.1))
                               : Qt.tint(theme.background, Qt.rgba(theme.foreground.r, theme.foreground.g,
                                                                   theme.foreground.b, 0.04))

                    ColumnLayout {
                        id: historyRowContent
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.verticalCenter: parent.verticalCenter
                        anchors.leftMargin: 10
                        anchors.rightMargin: 10
                        spacing: 2

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 8

                            Label {
                                text: syncHistoryDialog.statusLabel(historyRow.modelData.status)
                                color: syncHistoryDialog.statusColor(historyRow.modelData.status)
                                font.bold: true
                            }
                            Item { Layout.fillWidth: true }
                            Label {
                                text: syncHistoryDialog.whenText(historyRow.modelData.timestamp, translator.language)
                                color: win.muted
                                font.pixelSize: 12
                            }
                        }
                        Label {
                            Layout.fillWidth: true
                            text: syncHistoryDialog.detailText(historyRow.modelData, translator.language)
                            color: win.muted
                            font.pixelSize: 12
                            wrapMode: Text.Wrap
                        }
                        Label {
                            Layout.fillWidth: true
                            visible: historyRow.modelData.error !== ""
                            text: historyRow.modelData.error
                            color: theme.colors.red || theme.accent
                            font.pixelSize: 12
                            wrapMode: Text.Wrap
                        }
                    }
                }
            }

            RowLayout {
                Layout.fillWidth: true
                Layout.topMargin: 4
                spacing: 8

                Button {
                    objectName: "syncHistoryClear"
                    visible: sync.history.length > 0
                    text: qsTr("Clear history")
                    flat: true
                    Material.roundedScale: theme.radius
                    onClicked: confirmDialog.ask(qsTr("Clear sync history?"), qsTr("This can't be undone."),
                                                 qsTr("Clear history"), () => sync.clearHistory())
                }
                Item { Layout.fillWidth: true }
                AccentButton {
                    id: historyDone
                    objectName: "syncHistoryDone"
                    text: qsTr("Done")
                    onClicked: syncHistoryDialog.close()
                }
            }
        }
    }

    // How this device reminds and archives. Each choice takes effect as it
    // is made, so there is nothing to save and nothing to lose by closing it.
    Dialog {
        id: settingsDialog
        objectName: "settings"
        anchors.centerIn: Overlay.overlay
        width: Math.min(860, win.width - 48)
        // Taller than a small window, it scrolls.
        height: Math.min(implicitHeight, win.height - 48)
        modal: true
        focus: true
        title: qsTr("Settings")
        Material.roundedScale: theme.radius
        background: Rectangle {
            color: theme.background
            border.color: theme.colors.selection
            radius: theme.radius
        }
        readonly property bool wide: width >= 700
        readonly property var storage: opened ? backend.storageSummary : ({})
        readonly property var weekdayNames: [
            qsTr("Mon"), qsTr("Tue"), qsTr("Wed"), qsTr("Thu"), qsTr("Fri"), qsTr("Sat"), qsTr("Sun")
        ]
        property string quietProblem: ""
        property string sweepTimeProblem: ""
        // Takes the language so the label follows a switch of it.
        function offsetText(minutes, language) { return backend.reminderLabel(minutes) }
        function applyQuiet() {
            quietProblem = quietBox.checked ? backend.setQuietHours(quietFrom.text, quietUntil.text)
                                            : backend.setQuietHours("", "")
        }
        function applySweepTime() {
            sweepTimeProblem = backend.setSweepReminderTime(sweepTimeField.text)
        }
        function retryFailed(queueId) {
            const res = sync.retryFailedItem(queueId)
            win.noticeCanUndo = false
            notice.text = res === "queued" ? qsTr("Retry queued.") : qsTr("Failed operation cleared.")
            noticeTimer.restart()
        }
        function dismissFailed(queueId) {
            const res = sync.dismissFailedItem(queueId)
            win.noticeCanUndo = false
            notice.text = res === "trashed" ? qsTr("Unsynced task moved to Trash.")
                                            : qsTr("Failed operation cleared.")
            noticeTimer.restart()
        }
        function eraseSummaryText(language) {
            const s = backend.storageSummary
            const parts = [
                qsTr("%Ln tasks (%1 active, %2 done)", "", (s.activeTasks || 0) + (s.completedTasks || 0) + (s.savedTasks || 0))
                    .arg(win.digits(s.activeTasks || 0, language))
                    .arg(win.digits(s.completedTasks || 0, language)),
                qsTr("%Ln archived", "", s.archivedTasks || 0),
                qsTr("%Ln in Trash", "", s.trashedTasks || 0)
            ]
            if (sync.signedIn && sync.pending > 0)
                parts.push(qsTr("%Ln unsynced changes", "", sync.pending))
            return qsTr("Every task, archived task, trashed task, and custom view on this device will be permanently removed (%1). This can't be undone.")
                       .arg(parts.join(" · "))
        }
        onAboutToShow: {
            // A box that was ticked by hand no longer follows what it shows,
            // so each is set from it again.
            remindersBox.checked = backend.remindersOn
            closedBox.checked = backend.remindWhenClosed
            archiveBox.checked = backend.autoArchive
            sweepReminderBox.checked = backend.sweepReminderEnabled
            sweepTimeField.text = backend.sweepReminderTime
            autoSyncBox.checked = sync.autoSync
            // The times as they are kept, or the usual night when none are.
            quietBox.checked = backend.quietStart !== ""
            quietFrom.text = backend.quietStart !== "" ? backend.quietStart : "22:00"
            quietUntil.text = backend.quietEnd !== "" ? backend.quietEnd : "07:00"
            quietProblem = ""
            sweepTimeProblem = ""
            settingsFlick.contentY = 0
        }
        // The section to start at, when it is not the first.
        property string startAt: ""
        function openAt(section) {
            startAt = section
            open()
        }
        // The view follows the keyboard, so starting at a section is
        // giving the keyboard to its first control.
        function focusSync() {
            if (!sync.available || sync.signingIn)
                remindersBox.forceActiveFocus()
            else if (sync.signedIn)
                syncNowButton.forceActiveFocus(Qt.TabFocusReason)
            else
                signInGoogle.forceActiveFocus(Qt.TabFocusReason)
        }
        onOpened: startAt === "sync" ? focusSync() : remindersBox.forceActiveFocus()
        onClosed: {
            startAt = ""
            matrix.forceActiveFocus()
        }

        contentItem: Flickable {
            id: settingsFlick
            implicitHeight: settingsRows.implicitHeight
            contentHeight: settingsRows.implicitHeight
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar {
                parent: settingsFlick.parent
                anchors.top: settingsFlick.top
                anchors.bottom: settingsFlick.bottom
                anchors.left: settingsFlick.right
                anchors.leftMargin: 6
                policy: settingsFlick.contentHeight > settingsFlick.height ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff
            }

            // Tab can reach a control that is scrolled out of sight, and
            // then the view follows it.
            Connections {
                target: win
                function onActiveFocusItemChanged() {
                    const item = win.activeFocusItem
                    let inside = item
                    while (inside && inside !== settingsRows)
                        inside = inside.parent
                    if (!settingsDialog.opened || !inside)
                        return
                    const top = item.mapToItem(settingsRows, 0, 0).y
                    const room = settingsFlick.contentHeight - settingsFlick.height
                    // Upwards far enough to bring a section's heading
                    // along with its first control.
                    if (top - 8 < settingsFlick.contentY)
                        settingsFlick.contentY = Math.max(0, top - 36)
                    else if (top + item.height + 8 > settingsFlick.contentY + settingsFlick.height)
                        settingsFlick.contentY = Math.min(room, top + item.height + 8 - settingsFlick.height)
                }
            }

        ColumnLayout {
            id: settingsRows
            width: settingsFlick.width
            spacing: 8
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            Shortcut { sequence: "Ctrl+,"; enabled: settingsDialog.opened; onActivated: settingsDialog.close() }

            GridLayout {
                Layout.fillWidth: true
                Layout.maximumWidth: settingsFlick.width
                columns: settingsDialog.wide ? 2 : 1
                columnSpacing: 24
                rowSpacing: 12
                uniformCellWidths: true

                // Left column: Reminders, Weekly sweep, Archive, Escalation
                ColumnLayout {
                    Layout.fillWidth: true
                    Layout.preferredWidth: 1
                    Layout.alignment: Qt.AlignTop
                    spacing: 2

                    Label {
                        text: qsTr("Reminders")
                        font.bold: true
                    }
                    CheckBox {
                        id: remindersBox
                        objectName: "settingsReminders"
                        implicitHeight: 36
                        text: qsTr("Remind me of due tasks")
                        onToggled: backend.remindersOn = checked
                    }
                    CheckBox {
                        id: closedBox
                        objectName: "settingsClosed"
                        implicitHeight: 36
                        visible: backend.canRemindWhenClosed
                        enabled: backend.remindersOn
                        text: qsTr("Also when GSD is closed")
                        onToggled: backend.remindWhenClosed = checked
                    }
                    Label {
                        Layout.fillWidth: true
                        Layout.topMargin: 2
                        text: qsTr("The reminder a new task starts with. A task that has one keeps it.")
                        color: win.muted
                        font.pixelSize: 12
                        wrapMode: Text.Wrap
                    }
                    Flow {
                        Layout.fillWidth: true
                        Layout.topMargin: 2
                        spacing: 6
                        Repeater {
                            model: backend.defaultReminderOffsets
                            delegate: Chip {
                                required property int modelData
                                objectName: "default-" + modelData
                                text: settingsDialog.offsetText(modelData, translator.language)
                                on: backend.defaultReminder === modelData
                                onClicked: backend.defaultReminder = modelData
                            }
                        }
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        Layout.topMargin: 4
                        spacing: 10

                        CheckBox {
                            id: quietBox
                            objectName: "settingsQuiet"
                            implicitHeight: 36
                            text: qsTr("Quiet hours")
                            onToggled: settingsDialog.applyQuiet()
                        }
                        Item { Layout.fillWidth: true }
                        TextField {
                            id: quietFrom
                            objectName: "settingsQuietFrom"
                            Layout.preferredWidth: 104
                            enabled: quietBox.checked
                            placeholderText: qsTr("From")
                            maximumLength: 5
                            Material.roundedScale: theme.radius
                            onTextEdited: settingsDialog.applyQuiet()
                            onAccepted: settingsDialog.close()
                        }
                        TextField {
                            id: quietUntil
                            objectName: "settingsQuietUntil"
                            Layout.preferredWidth: 104
                            enabled: quietBox.checked
                            placeholderText: qsTr("Until")
                            maximumLength: 5
                            Material.roundedScale: theme.radius
                            onTextEdited: settingsDialog.applyQuiet()
                            onAccepted: settingsDialog.close()
                        }
                    }
                    Label {
                        objectName: "settingsQuietHint"
                        Layout.fillWidth: true
                        visible: quietBox.checked
                        text: settingsDialog.quietProblem !== ""
                                  ? settingsDialog.quietProblem
                                  : backend.describeQuietHours(quietFrom.text, quietUntil.text, translator.language)
                        color: settingsDialog.quietProblem !== "" ? (theme.colors.red || theme.accent) : win.muted
                        font.pixelSize: 12
                        wrapMode: Text.Wrap
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        Layout.topMargin: 6
                        spacing: 8

                        Label {
                            text: qsTr("Weekly sweep")
                            font.bold: true
                        }
                        Item { Layout.fillWidth: true }
                        Chip {
                            objectName: "settingsStartSweep"
                            text: qsTr("Start sweep")
                            on: false
                            onClicked: {
                                settingsDialog.close()
                                sweepDialog.openSweep()
                            }
                        }
                    }
                    CheckBox {
                        id: sweepReminderBox
                        objectName: "settingsSweepReminder"
                        implicitHeight: 36
                        text: qsTr("Weekly sweep reminder")
                        onToggled: backend.sweepReminderEnabled = checked
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        visible: sweepReminderBox.checked
                        spacing: 8

                        Flow {
                            Layout.fillWidth: true
                            spacing: 4
                            Repeater {
                                model: 7
                                delegate: Chip {
                                    required property int index
                                    objectName: "sweepDay-" + (index + 1)
                                    text: settingsDialog.weekdayNames[index]
                                    on: backend.sweepReminderWeekday === (index + 1)
                                    onClicked: backend.sweepReminderWeekday = index + 1
                                }
                            }
                        }
                        TextField {
                            id: sweepTimeField
                            objectName: "settingsSweepTime"
                            Layout.preferredWidth: 96
                            placeholderText: qsTr("Time")
                            maximumLength: 5
                            Material.roundedScale: theme.radius
                            onTextEdited: settingsDialog.applySweepTime()
                            onAccepted: settingsDialog.close()
                        }
                    }
                    Label {
                        objectName: "settingsSweepHint"
                        Layout.fillWidth: true
                        visible: sweepReminderBox.checked && settingsDialog.sweepTimeProblem !== ""
                        text: settingsDialog.sweepTimeProblem
                        color: theme.colors.red || theme.accent
                        font.pixelSize: 12
                        wrapMode: Text.Wrap
                    }

                    Label {
                        Layout.topMargin: 6
                        text: qsTr("Archive")
                        font.bold: true
                    }
                    CheckBox {
                        id: archiveBox
                        objectName: "settingsArchive"
                        implicitHeight: 36
                        text: qsTr("Archive completed tasks by themselves")
                        onToggled: backend.autoArchive = checked
                    }
                    Flow {
                        Layout.fillWidth: true
                        spacing: 8
                        Repeater {
                            model: [30, 60, 90]
                            delegate: Chip {
                                required property int modelData
                                objectName: "archive-" + modelData
                                text: qsTr("After %Ln days", "", modelData)
                                on: backend.archiveAfterDays === modelData
                                onClicked: backend.archiveAfterDays = modelData
                            }
                        }
                    }

                    Label {
                        Layout.topMargin: 6
                        text: qsTr("Escalate due tasks")
                        font.bold: true
                    }
                    Flow {
                        Layout.fillWidth: true
                        spacing: 8
                        Repeater {
                            model: [0, 1, 2, 3, 7]
                            delegate: Chip {
                                required property int modelData
                                objectName: "escalation-" + modelData
                                text: modelData === 0 ? qsTr("Off")
                                    : modelData === 7 ? qsTr("1 week")
                                    : qsTr("%Ln days", "", modelData)
                                on: backend.escalationWindow === modelData
                                onClicked: backend.escalationWindow = modelData
                            }
                        }
                    }
                }

                // Right column: Sync & Data management
                ColumnLayout {
                    Layout.fillWidth: true
                    Layout.preferredWidth: 1
                    Layout.alignment: Qt.AlignTop
                    spacing: 4

                    Label {
                        text: qsTr("Sync")
                        font.bold: true
                    }
                    Label {
                        objectName: "syncIntro"
                        Layout.fillWidth: true
                        visible: !sync.signedIn
                        text: !sync.available
                                  ? qsTr("Sync is for the tasks in the usual place, not for a file opened with --data.")
                                  : sync.asking ? qsTr("Signed in as %1, with a question to answer first.").arg(sync.email)
                                  : sync.signingIn ? qsTr("Finish signing in in your browser. It brings you back here.")
                                  : sync.health === "expired"
                                        ? qsTr("Your sign-in has ended. Sign in again to go on syncing. Your tasks and the changes that wait are kept.")
                                        : qsTr("Sync your tasks with GSD on your other devices. Sign in as you do there.")
                        color: win.muted
                        font.pixelSize: 12
                        wrapMode: Text.Wrap
                    }
                    Label {
                        objectName: "syncProblem"
                        Layout.fillWidth: true
                        visible: sync.problem !== "" && !sync.signedIn && !sync.signingIn
                        text: sync.problem === "offline" ? qsTr("The server could not be reached. Check your connection and try again.")
                                  : sync.problem === "browser" ? qsTr("No browser could be opened to sign in with.")
                                  : qsTr("The sign-in was not completed. Try again.")
                        color: theme.colors.red || theme.accent
                        font.pixelSize: 12
                        wrapMode: Text.Wrap
                    }
                    Flow {
                        Layout.fillWidth: true
                        visible: sync.available && !sync.signedIn && !sync.asking
                        spacing: 8
                        Chip {
                            id: signInGoogle
                            objectName: "signIn-google"
                            visible: !sync.signingIn
                            text: qsTr("Sign in with %1").arg("Google")
                            onClicked: sync.signIn("google")
                        }
                        Chip {
                            objectName: "signIn-apple"
                            visible: !sync.signingIn
                            text: qsTr("Sign in with %1").arg("Apple")
                            onClicked: sync.signIn("apple")
                        }
                        Chip {
                            objectName: "signIn-github"
                            visible: !sync.signingIn
                            text: qsTr("Sign in with %1").arg("GitHub")
                            onClicked: sync.signIn("github")
                        }
                        Chip {
                            objectName: "signInCancel"
                            visible: sync.signingIn
                            text: qsTr("Cancel")
                            onClicked: sync.cancelSignIn()
                        }
                    }
                    Label {
                        objectName: "syncAccount"
                        Layout.fillWidth: true
                        visible: sync.signedIn
                        text: sync.email !== "" ? qsTr("Signed in as %1").arg(sync.email) : qsTr("Signed in")
                        elide: Text.ElideMiddle
                    }
                    Label {
                        objectName: "syncStatus"
                        Layout.fillWidth: true
                        visible: sync.signedIn
                        text: win.syncStatus(translator.language)
                        color: sync.health === "ok" || sync.health === "offline" ? win.muted : (theme.colors.red || theme.accent)
                        font.pixelSize: 12
                        wrapMode: Text.Wrap
                    }
                    CheckBox {
                        id: autoSyncBox
                        objectName: "settingsAutoSync"
                        implicitHeight: 36
                        visible: sync.signedIn
                        checked: sync.autoSync
                        text: qsTr("Auto-sync in background")
                        onToggled: sync.autoSync = checked
                    }
                    Flow {
                        Layout.fillWidth: true
                        visible: sync.signedIn && sync.autoSync
                        spacing: 6
                        Repeater {
                            model: [1, 2, 5, 10, 15, 30]
                            delegate: Chip {
                                required property int modelData
                                objectName: "syncInterval-" + modelData
                                text: qsTr("%Ln min", "", modelData)
                                on: sync.syncIntervalMinutes === modelData
                                onClicked: sync.syncIntervalMinutes = modelData
                            }
                        }
                    }
                    Flow {
                        Layout.fillWidth: true
                        visible: sync.signedIn || (sync.available && !sync.signingIn && sync.historyCount > 0)
                        spacing: 6
                        Chip {
                            id: syncNowButton
                            objectName: "syncNow"
                            visible: sync.signedIn
                            text: sync.busy ? qsTr("Syncing…") : qsTr("Sync now")
                            enabled: !sync.busy && !sync.deletingAccount && !sync.signingOutEverywhere
                            opacity: enabled ? 1 : 0.6
                            onClicked: sync.syncNow()
                        }
                        Chip {
                            objectName: "signOut"
                            visible: sync.signedIn
                            text: qsTr("Sign out")
                            enabled: !sync.deletingAccount && !sync.signingOutEverywhere
                            opacity: enabled ? 1 : 0.6
                            onClicked: sync.signOut()
                        }
                        Chip {
                            objectName: "signOutEverywhereButton"
                            visible: sync.signedIn
                            text: sync.signingOutEverywhere ? qsTr("Signing out…") : qsTr("Sign out everywhere…")
                            enabled: !sync.deletingAccount && !sync.signingOutEverywhere
                            opacity: enabled ? 1 : 0.6
                            onClicked: {
                                const msg = sync.pending > 0
                                    ? qsTr("Signs out every device and assistant token for this account. %Ln unsynced changes on this device stay here until you sign in again.", "", sync.pending)
                                    : qsTr("Signs out every device and assistant token for this account.")
                                confirmDialog.ask(qsTr("Sign out of all devices?"), msg,
                                                  qsTr("Sign out everywhere"), () => sync.signOutEverywhere())
                            }
                        }
                        Chip {
                            objectName: "copyAuthTokenButton"
                            visible: sync.signedIn
                            text: qsTr("Copy auth token")
                            enabled: !sync.deletingAccount && !sync.signingOutEverywhere
                            opacity: enabled ? 1 : 0.6
                            onClicked: {
                                win.noticeCanUndo = false
                                notice.text = sync.copyAuthToken()
                                    ? qsTr("Auth token copied to the clipboard.")
                                    : qsTr("Sign in again to copy your token.")
                                noticeTimer.restart()
                            }
                        }
                        Chip {
                            id: syncHistoryButton
                            objectName: "syncHistoryButton"
                            visible: sync.available && !sync.signingIn && (sync.signedIn || sync.historyCount > 0)
                            text: qsTr("Sync history")
                            enabled: !sync.deletingAccount && !sync.signingOutEverywhere
                            opacity: enabled ? 1 : 0.6
                            onClicked: syncHistoryDialog.open()
                        }
                        Button {
                            id: deleteAccountButton
                            objectName: "deleteAccountButton"
                            visible: sync.signedIn
                            text: sync.deletingAccount ? qsTr("Deleting…") : qsTr("Delete account…")
                            flat: true
                            topInset: 0
                            bottomInset: 0
                            implicitHeight: 30
                            leftPadding: 10
                            rightPadding: 10
                            enabled: !sync.busy && !sync.deletingAccount && !sync.signingOutEverywhere
                            Material.foreground: theme.colors.red || theme.accent
                            Material.roundedScale: theme.radius
                            onClicked: deleteAccountDialog.open()
                        }
                    }
                    Label {
                        objectName: "syncDeletionProblem"
                        Layout.fillWidth: true
                        visible: sync.deletionProblem !== ""
                        text: sync.deletionProblem === "expired"
                                  ? qsTr("Your sign-in has ended. Sign in again to delete your account.")
                              : sync.deletionProblem === "partial-auth"
                                  ? qsTr("Some synced tasks were removed from the server, and your sign-in ended before the account could be deleted. Your tasks on this device are kept. Sign in again to finish.")
                              : sync.deletionProblem === "partial-retry"
                                  ? qsTr("Some synced tasks were removed from the server, but your account could not be deleted. Your tasks on this device are kept. Sign in again to finish.")
                              : sync.deletionProblem === "local-incomplete"
                                  ? qsTr("Your account was deleted from the server, but some data on this device could not be erased.")
                                  : qsTr("Your account could not be deleted right now. Check your connection and try again.")
                        color: theme.colors.red || theme.accent
                        font.pixelSize: 12
                        wrapMode: Text.Wrap
                    }

                    // End-to-end encryption (`GSD-E2EE-v1`) section.
                    ColumnLayout {
                        objectName: "e2eeSection"
                        Layout.fillWidth: true
                        Layout.topMargin: 6
                        visible: sync.signedIn && sync.e2eeState !== ""
                        spacing: 6

                        Label {
                            text: qsTr("End-to-end encryption")
                            font.bold: true
                            font.pixelSize: 12
                        }
                        Label {
                            objectName: "e2eeStatusLabel"
                            Layout.fillWidth: true
                            font.pixelSize: 12
                            wrapMode: Text.Wrap
                            color: sync.e2eeAlarm ? (theme.colors.red || theme.accent) : win.muted
                            text: sync.e2eeState === "plaintext"
                                      ? (sync.e2eeEnrollEnabled
                                         ? qsTr("Optional zero-knowledge encryption keeps synced tasks unreadable to the server.")
                                         : qsTr("Not yet enabled on this server."))
                                  : sync.e2eeState === "active"
                                      ? qsTr("Active · Key v%1. Synced tasks are encrypted on this device.").arg(sync.e2eeKeyVersion)
                                  : sync.e2eeState === "locked"
                                      ? qsTr("Sync is paused until you unlock your encryption vault.")
                                  : sync.e2eeState === "migrating"
                                      ? qsTr("Encryption migration in progress. Resume or abort to continue syncing.")
                                  : sync.e2eeState === "rotating"
                                      ? qsTr("Encryption key rotation is in progress on another device.")
                                  : sync.e2eeState === "key_version_mismatch"
                                      ? qsTr("Your encryption key rotated to v%1. Unlock with your new passphrase or Recovery Key.").arg(sync.e2eeKeyVersion)
                                  : sync.e2eeState === "vault_changed"
                                      ? qsTr("Security notice: your encryption vault was reset on another device. Verify before unlocking.")
                                  : sync.e2eeState === "pin_downgrade"
                                      ? qsTr("Security warning: the server reported no encryption vault for a previously encrypted account. Sync is paused.")
                                  : sync.e2eeState === "pin_rollback"
                                      ? qsTr("Security warning: the server returned an older vault version than previously verified. Sync is paused.")
                                  : qsTr("Update GSD to unlock this encryption vault.")
                        }
                        Label {
                            Layout.fillWidth: true
                            visible: sync.e2eeProgressTotal > 0
                            text: qsTr("Encrypted %1 of %2 tasks…").arg(sync.e2eeProgressCompleted).arg(sync.e2eeProgressTotal)
                            color: win.muted
                            font.pixelSize: 12
                        }
                        Label {
                            objectName: "e2eeErrorLabel"
                            Layout.fillWidth: true
                            visible: sync.e2eeError !== ""
                            text: sync.e2eeError
                            color: theme.colors.red || theme.accent
                            font.pixelSize: 12
                            wrapMode: Text.Wrap
                        }
                        Flow {
                            Layout.fillWidth: true
                            spacing: 6
                            Chip {
                                visible: sync.e2eeState === "plaintext" && sync.e2eeEnrollEnabled
                                enabled: !sync.e2eeBusy
                                text: qsTr("Enable encryption…")
                                onClicked: e2eeDialog.openAction("enable")
                            }
                            Chip {
                                visible: sync.e2eeState === "locked" || sync.e2eeState === "key_version_mismatch"
                                enabled: !sync.e2eeBusy
                                text: qsTr("Unlock vault…")
                                onClicked: e2eeDialog.openAction("unlock")
                            }
                            Chip {
                                visible: sync.e2eeState === "migrating"
                                enabled: !sync.e2eeBusy
                                text: qsTr("Resume migration…")
                                onClicked: e2eeDialog.openAction("resume")
                            }
                            Chip {
                                visible: sync.e2eeState === "migrating"
                                enabled: !sync.e2eeBusy
                                text: qsTr("Abort migration")
                                onClicked: sync.e2eeAbortMigration()
                            }
                            Chip {
                                visible: sync.e2eeState === "active"
                                enabled: !sync.e2eeBusy
                                text: qsTr("Change passphrase…")
                                onClicked: e2eeDialog.openAction("change")
                            }
                            Chip {
                                visible: sync.e2eeState === "active" && sync.e2eeCanResetOnDevice
                                enabled: !sync.e2eeBusy
                                text: qsTr("Forgot passphrase? Reset on this device…")
                                onClicked: e2eeDialog.openAction("forgot")
                            }
                            Chip {
                                visible: sync.e2eeState === "active"
                                enabled: !sync.e2eeBusy
                                text: qsTr("Regenerate Recovery Key")
                                onClicked: sync.e2eeRegenerateRecoveryKey()
                            }
                            Chip {
                                visible: sync.e2eeState === "active"
                                enabled: !sync.e2eeBusy
                                text: qsTr("Copy MCP key JSON")
                                onClicked: sync.e2eeCopyMcpKey()
                            }
                            Chip {
                                visible: sync.e2eeState === "active"
                                enabled: !sync.e2eeBusy
                                text: qsTr("Rotate encryption key…")
                                onClicked: e2eeDialog.openAction("rotate")
                            }
                            Chip {
                                visible: sync.e2eeState === "rotating"
                                enabled: !sync.e2eeBusy
                                text: qsTr("Abort key rotation")
                                onClicked: sync.e2eeAbortRotation()
                            }
                            Chip {
                                visible: sync.e2eeState === "vault_changed"
                                enabled: !sync.e2eeBusy
                                text: qsTr("Confirm reset & unlock…")
                                onClicked: e2eeDialog.openAction("ack")
                            }
                            Chip {
                                visible: sync.e2eeState === "active" || sync.e2eeState === "locked"
                                enabled: !sync.e2eeBusy
                                text: qsTr("Reset vault…")
                                onClicked: e2eeDialog.openAction("reset")
                            }
                        }
                    }

                    // Per-item recovery for failed sync operations.
                    ColumnLayout {
                        objectName: "failedSyncSection"
                        Layout.fillWidth: true
                        Layout.topMargin: 4
                        visible: sync.failedItems.length > 0
                        spacing: 4

                        Label {
                            text: qsTr("Failed sync operations")
                            font.bold: true
                            font.pixelSize: 12
                        }
                        Repeater {
                            model: sync.failedItems
                            delegate: RowLayout {
                                id: failRow
                                required property int index
                                required property var modelData
                                objectName: "failedSyncRow-" + index
                                Layout.fillWidth: true
                                spacing: 6

                                ColumnLayout {
                                    Layout.fillWidth: true
                                    spacing: 1
                                    Label {
                                        Layout.fillWidth: true
                                        text: failRow.modelData.title
                                        font.pixelSize: 12
                                        font.bold: true
                                        elide: Text.ElideRight
                                    }
                                    Label {
                                        Layout.fillWidth: true
                                        text: failRow.modelData.operation + " · "
                                              + (failRow.modelData.error || qsTr("Sync failed"))
                                        color: win.muted
                                        font.pixelSize: 11
                                        elide: Text.ElideRight
                                    }
                                }
                                Chip {
                                    objectName: "failedSyncRetry-" + failRow.index
                                    text: qsTr("Retry")
                                    on: false
                                    onClicked: settingsDialog.retryFailed(failRow.modelData.id)
                                }
                                Chip {
                                    objectName: "failedSyncDismiss-" + failRow.index
                                    text: qsTr("Dismiss")
                                    on: false
                                    onClicked: settingsDialog.dismissFailed(failRow.modelData.id)
                                }
                            }
                        }
                    }

                    // Local storage breakdown & data management actions.
                    Label {
                        Layout.topMargin: 8
                        text: qsTr("Data & storage")
                        font.bold: true
                    }
                    Label {
                        objectName: "storageSummaryTotal"
                        Layout.fillWidth: true
                        text: qsTr("%1 KB · %Ln tasks on this device", "", settingsDialog.storage.totalTasks || 0)
                                  .arg(settingsDialog.storage.estimatedKb || "0.0")
                        font.pixelSize: 12
                    }
                    Label {
                        objectName: "storageSummaryBreakdown"
                        Layout.fillWidth: true
                        text: qsTr("Active: %1 · Saved: %2 · Done: %3 · Archived: %4 · Trash: %5")
                                  .arg(win.digits(settingsDialog.storage.activeTasks || 0, translator.language))
                                  .arg(win.digits(settingsDialog.storage.savedTasks || 0, translator.language))
                                  .arg(win.digits(settingsDialog.storage.completedTasks || 0, translator.language))
                                  .arg(win.digits(settingsDialog.storage.archivedTasks || 0, translator.language))
                                  .arg(win.digits(settingsDialog.storage.trashedTasks || 0, translator.language))
                        color: win.muted
                        font.pixelSize: 12
                        wrapMode: Text.Wrap
                    }
                    Flow {
                        Layout.fillWidth: true
                        Layout.topMargin: 2
                        spacing: 6

                        Chip {
                            objectName: "settingsExportBtn"
                            text: qsTr("Export backup")
                            on: false
                            onClicked: win.startExport()
                        }
                        Chip {
                            objectName: "settingsImportBtn"
                            text: qsTr("Import backup")
                            on: false
                            onClicked: win.startImport()
                        }
                        Button {
                            id: eraseLocalDataButton
                            objectName: "eraseLocalDataButton"
                            text: qsTr("Erase local data…")
                            flat: true
                            topInset: 0
                            bottomInset: 0
                            implicitHeight: 30
                            leftPadding: 10
                            rightPadding: 10
                            Material.foreground: theme.colors.red || theme.accent
                            Material.roundedScale: theme.radius
                            onClicked: confirmDialog.ask(
                                qsTr("Erase all local data?"),
                                settingsDialog.eraseSummaryText(translator.language),
                                qsTr("Erase local data"),
                                () => backend.eraseLocalData(),
                                true)
                        }
                    }
                }
            }

            RowLayout {
                Layout.fillWidth: true
                Layout.topMargin: 2
                spacing: 8

                Item { Layout.fillWidth: true }
                AccentButton {
                    id: settingsDone
                    objectName: "settingsDone"
                    text: qsTr("Done")
                    onClicked: settingsDialog.close()
                }
            }
        }
        }
    }

    // The smart views: the pinned ones first. Enter opens one; the letters
    // under the list pin it, make a new one, or change or delete one of
    // the user's own.
    Popup {
        id: viewMenu
        objectName: "views"
        anchors.centerIn: Overlay.overlay
        width: Math.min(440, win.width - 64)
        modal: true
        focus: true
        padding: 12
        background: Rectangle {
            color: theme.background
            border.color: theme.colors.selection
            radius: theme.radius
        }
        readonly property var entries: backend.views
        readonly property var current: viewList.currentIndex >= 0 && viewList.currentIndex < entries.length
                                       ? entries[viewList.currentIndex] : null
        // What runs once the list has closed and handed the keyboard back.
        property var afterClose: null

        function rowOf(id) {
            for (let i = 0; i < entries.length; ++i)
                if (entries[i].id === id)
                    return i
            return -1
        }
        function pick(row) {
            if (row < 0 || row >= entries.length)
                return
            const id = entries[row].id
            afterClose = () => win.openView(id)
            close()
        }
        function pin() {
            if (!current)
                return
            // Pinning moves the view up the list, and the keyboard goes
            // with it.
            const id = current.id
            backend.togglePin(id)
            viewList.currentIndex = rowOf(id)
        }
        function make() {
            afterClose = () => viewEditor.openFor("")
            close()
        }
        function change() {
            if (!current || current.builtIn)
                return
            const id = current.id
            afterClose = () => viewEditor.openFor(id)
            close()
        }
        function remove() {
            if (!current || current.builtIn)
                return
            const id = current.id, name = current.name
            afterClose = () => confirmDialog.ask(qsTr("Delete the view \"%1\"?").arg(name),
                                                 qsTr("Its tasks stay where they are. This can't be undone."),
                                                 qsTr("Delete the view"), () => backend.deleteView(id))
            close()
        }
        onAboutToShow: viewList.currentIndex = Math.max(0, rowOf(backend.viewId))
        onOpened: viewList.forceActiveFocus()
        onClosed: {
            matrix.forceActiveFocus()
            const then = afterClose
            afterClose = null
            if (then)
                then()
        }

        contentItem: ColumnLayout {
            spacing: 6
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            Label {
                Layout.fillWidth: true
                Layout.leftMargin: 8
                Layout.rightMargin: 8
                text: qsTr("Smart views")
                font.bold: true
            }
            // J and K move as the arrows do; the other letters are the
            // ones under the list.
            Shortcut { sequence: "J"; enabled: viewMenu.opened; onActivated: viewList.incrementCurrentIndex() }
            Shortcut { sequence: "K"; enabled: viewMenu.opened; onActivated: viewList.decrementCurrentIndex() }
            Shortcut { sequence: "P"; enabled: viewMenu.opened; onActivated: viewMenu.pin() }
            Shortcut { sequence: "N"; enabled: viewMenu.opened; onActivated: viewMenu.make() }
            Shortcut { sequence: "E"; enabled: viewMenu.opened; onActivated: viewMenu.change() }
            Shortcut { sequences: ["D", "Delete"]; enabled: viewMenu.opened; onActivated: viewMenu.remove() }
            Shortcut { sequence: "V"; enabled: viewMenu.opened; onActivated: viewMenu.close() }
            ListView {
                id: viewList
                objectName: "viewList"
                Layout.fillWidth: true
                Layout.preferredHeight: Math.min(contentHeight, win.height - 190)
                model: viewMenu.entries
                focus: true
                clip: true
                boundsBehavior: Flickable.StopAtBounds
                keyNavigationEnabled: true
                Keys.onReturnPressed: viewMenu.pick(currentIndex)
                Keys.onEnterPressed: viewMenu.pick(currentIndex)
                Keys.onSpacePressed: viewMenu.pick(currentIndex)
                delegate: Rectangle {
                    id: viewRow
                    required property int index
                    required property var modelData
                    objectName: "viewRow-" + modelData.id
                    width: ListView.view.width
                    height: 36
                    radius: Math.min(4, theme.radius)
                    color: ListView.isCurrentItem ? Qt.tint(theme.background, Qt.rgba(theme.foreground.r, theme.foreground.g,
                                                                                      theme.foreground.b, 0.1))
                                                  : "transparent"
                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 8
                        anchors.rightMargin: 8
                        spacing: 8
                        Label {
                            Layout.fillWidth: true
                            text: win.viewLabel(viewRow.modelData.id, viewRow.modelData.name)
                            font.bold: viewRow.modelData.id === backend.viewId
                            elide: Text.ElideRight
                        }
                        Label {
                            objectName: "pinned"
                            visible: viewRow.modelData.pinned
                            text: qsTr("Pinned")
                            color: theme.accent
                            font.pixelSize: 12
                        }
                        Label {
                            visible: !viewRow.modelData.builtIn
                            text: qsTr("Yours")
                            color: win.muted
                            font.pixelSize: 12
                        }
                        Label {
                            objectName: "viewCount"
                            Layout.minimumWidth: 24
                            text: win.digits(viewRow.modelData.count, translator.language)
                            color: win.muted
                            horizontalAlignment: Text.AlignRight
                        }
                    }
                    MouseArea {
                        anchors.fill: parent
                        onClicked: viewMenu.pick(viewRow.index)
                    }
                }
            }
            Label {
                Layout.fillWidth: true
                Layout.leftMargin: 8
                Layout.rightMargin: 8
                Layout.topMargin: 4
                // The last two are for a view of the user's own.
                text: viewMenu.current && !viewMenu.current.builtIn
                      ? qsTr("Enter opens it · P pins it · N makes a new one · E changes it · D deletes it")
                      : qsTr("Enter opens it · P pins it · N makes a new one")
                color: win.muted
                font.pixelSize: 12
                wrapMode: Text.Wrap
            }
        }
    }

    // A view of the user's own: its name, and what a task must be to show
    // in it. Everything that is chosen must hold.
    Dialog {
        id: viewEditor
        objectName: "viewEditor"
        anchors.centerIn: Overlay.overlay
        width: Math.min(560, win.width - 48)
        // Taller than a small window, it scrolls.
        height: Math.min(implicitHeight, win.height - 48)
        modal: true
        focus: true
        title: viewId === "" ? qsTr("New smart view") : qsTr("Change the smart view")
        Material.roundedScale: theme.radius
        background: Rectangle {
            color: theme.background
            border.color: theme.colors.selection
            radius: theme.radius
        }
        property string viewId: ""
        property string status: "all"
        property var quadrants: []
        property var recurrence: []
        property var flags: ({})
        property string problem: ""

        function openFor(id) {
            const form = backend.view(id)
            viewId = form.id
            viewNameField.text = form.name
            status = form.status
            quadrants = Array.from(form.quadrants)
            recurrence = Array.from(form.recurrence)
            flags = { overdue: form.overdue, dueToday: form.dueToday, dueThisWeek: form.dueThisWeek,
                      noDueDate: form.noDueDate, recentlyAdded: form.recentlyAdded,
                      recentlyCompleted: form.recentlyCompleted, readyToWork: form.readyToWork }
            viewDueFromField.text = form.dueFrom
            viewDueUntilField.text = form.dueUntil
            viewTagsField.text = form.tags
            viewSearchField.text = form.search
            problem = ""
            viewFlick.contentY = 0
            open()
        }
        // The list with the value put in, or taken out when it was there.
        function toggled(list, value) {
            const next = list.filter(entry => entry !== value)
            if (next.length === list.length)
                next.push(value)
            return next
        }
        function flip(flag) {
            const next = Object.assign({}, flags)
            next[flag] = !next[flag]
            flags = next
        }
        function save() {
            const form = Object.assign({ name: viewNameField.text, status: status, quadrants: quadrants,
                                         recurrence: recurrence, dueFrom: viewDueFromField.text,
                                         dueUntil: viewDueUntilField.text, tags: viewTagsField.text,
                                         search: viewSearchField.text }, flags)
            problem = backend.saveView(viewId, form)
            if (problem === "") {
                close()
                win.show(3)
            }
        }
        onOpened: viewNameField.forceActiveFocus()
        onClosed: matrix.forceActiveFocus()

        contentItem: Flickable {
            id: viewFlick
            implicitHeight: viewRows.implicitHeight
            contentHeight: viewRows.implicitHeight
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar {
                parent: viewFlick.parent
                anchors.top: viewFlick.top
                anchors.bottom: viewFlick.bottom
                anchors.left: viewFlick.right
                anchors.leftMargin: 6
                policy: viewFlick.contentHeight > viewFlick.height ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff
            }

            // Tab can reach a control that is scrolled out of sight, and
            // then the view follows it.
            Connections {
                target: win
                function onActiveFocusItemChanged() {
                    const item = win.activeFocusItem
                    let inside = item
                    while (inside && inside !== viewRows)
                        inside = inside.parent
                    if (!viewEditor.opened || !inside)
                        return
                    const top = item.mapToItem(viewRows, 0, 0).y
                    const room = viewFlick.contentHeight - viewFlick.height
                    if (top - 8 < viewFlick.contentY)
                        viewFlick.contentY = Math.max(0, top - 36)
                    else if (top + item.height + 8 > viewFlick.contentY + viewFlick.height)
                        viewFlick.contentY = Math.min(room, top + item.height + 8 - viewFlick.height)
                }
            }

        ColumnLayout {
            id: viewRows
            width: viewFlick.width
            spacing: 6
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            Shortcut {
                sequences: ["Ctrl+Return", "Ctrl+Enter", "Ctrl+S"]
                enabled: viewEditor.opened
                onActivated: viewEditor.save()
            }

            TextField {
                id: viewNameField
                objectName: "viewName"
                Layout.fillWidth: true
                Layout.topMargin: 6
                placeholderText: qsTr("Name")
                maximumLength: 60
                Material.roundedScale: theme.radius
                onAccepted: viewEditor.save()
            }

            Label { text: qsTr("Show"); font.bold: true; Layout.topMargin: 6 }
            Flow {
                Layout.fillWidth: true
                spacing: 8
                Repeater {
                    model: [
                        { value: "all", label: qsTr("All tasks") },
                        { value: "active", label: qsTr("To do") },
                        { value: "completed", label: qsTr("Completed") }
                    ]
                    delegate: Chip {
                        required property var modelData
                        objectName: "viewStatus-" + modelData.value
                        text: modelData.label
                        on: viewEditor.status === modelData.value
                        onClicked: viewEditor.status = modelData.value
                    }
                }
            }

            Label { text: qsTr("In these quadrants"); font.bold: true; Layout.topMargin: 6 }
            Flow {
                Layout.fillWidth: true
                spacing: 8
                Repeater {
                    model: ["urgent-important", "not-urgent-important", "urgent-not-important", "not-urgent-not-important"]
                    delegate: Chip {
                        required property string modelData
                        required property int index
                        objectName: "viewQuadrant-" + index
                        text: win.quadrantNames[index]
                        on: viewEditor.quadrants.includes(modelData)
                        onClicked: viewEditor.quadrants = viewEditor.toggled(viewEditor.quadrants, modelData)
                    }
                }
            }

            Label { text: qsTr("Due"); font.bold: true; Layout.topMargin: 6 }
            Flow {
                Layout.fillWidth: true
                spacing: 8
                Repeater {
                    model: [
                        { flag: "overdue", label: qsTr("Overdue") },
                        { flag: "dueToday", label: qsTr("Due today") },
                        { flag: "dueThisWeek", label: qsTr("Due this week") },
                        { flag: "noDueDate", label: qsTr("No due date") }
                    ]
                    delegate: Chip {
                        required property var modelData
                        objectName: "viewFlag-" + modelData.flag
                        text: modelData.label
                        on: viewEditor.flags[modelData.flag] === true
                        onClicked: viewEditor.flip(modelData.flag)
                    }
                }
            }
            RowLayout {
                Layout.fillWidth: true
                Layout.topMargin: 2
                spacing: 8
                TextField {
                    id: viewDueFromField
                    objectName: "viewDueFrom"
                    Layout.fillWidth: true
                    Layout.preferredWidth: 1
                    placeholderText: qsTr("From")
                    maximumLength: 10
                    Material.roundedScale: theme.radius
                    Keys.onUpPressed: text = backend.shiftDate(text, 1)
                    Keys.onDownPressed: text = backend.shiftDate(text, -1)
                    onAccepted: viewEditor.save()
                }
                TextField {
                    id: viewDueUntilField
                    objectName: "viewDueUntil"
                    Layout.fillWidth: true
                    Layout.preferredWidth: 1
                    placeholderText: qsTr("Until")
                    maximumLength: 10
                    Material.roundedScale: theme.radius
                    Keys.onUpPressed: text = backend.shiftDate(text, 1)
                    Keys.onDownPressed: text = backend.shiftDate(text, -1)
                    onAccepted: viewEditor.save()
                }
            }
            Label {
                objectName: "viewDueHint"
                Layout.fillWidth: true
                readonly property string fromDesc: backend.describeDue(viewDueFromField.text, "", translator.language)
                readonly property string untilDesc: backend.describeDue(viewDueUntilField.text, "", translator.language)
                visible: viewDueFromField.activeFocus || viewDueUntilField.activeFocus
                         || viewDueFromField.text.trim() !== "" || viewDueUntilField.text.trim() !== ""
                text: fromDesc !== "" && untilDesc !== "" ? qsTr("%1 to %2").arg(fromDesc).arg(untilDesc)
                    : fromDesc !== "" ? qsTr("From %1").arg(fromDesc)
                    : untilDesc !== "" ? qsTr("Until %1").arg(untilDesc)
                    : qsTr("Write the date as year-month-day, like 2026-12-31")
                color: fromDesc !== "" || untilDesc !== "" ? theme.foreground : win.muted
                font.pixelSize: 12
                wrapMode: Text.Wrap
            }

            Label { text: qsTr("Repeating"); font.bold: true; Layout.topMargin: 6 }
            Flow {
                Layout.fillWidth: true
                spacing: 8
                Repeater {
                    model: [
                        { value: "none", label: qsTr("Not at all") },
                        { value: "daily", label: qsTr("Daily") },
                        { value: "weekly", label: qsTr("Weekly") },
                        { value: "monthly", label: qsTr("Monthly") }
                    ]
                    delegate: Chip {
                        required property var modelData
                        objectName: "viewRepeat-" + modelData.value
                        text: modelData.label
                        on: viewEditor.recurrence.includes(modelData.value)
                        onClicked: viewEditor.recurrence = viewEditor.toggled(viewEditor.recurrence, modelData.value)
                    }
                }
            }

            Label { text: qsTr("And only"); font.bold: true; Layout.topMargin: 6 }
            Flow {
                Layout.fillWidth: true
                spacing: 8
                Repeater {
                    model: [
                        { flag: "recentlyAdded", label: qsTr("Added in the last 7 days") },
                        { flag: "recentlyCompleted", label: qsTr("Completed in the last 7 days") },
                        { flag: "readyToWork", label: qsTr("Ready to work") }
                    ]
                    delegate: Chip {
                        required property var modelData
                        objectName: "viewFlag-" + modelData.flag
                        text: modelData.label
                        on: viewEditor.flags[modelData.flag] === true
                        onClicked: viewEditor.flip(modelData.flag)
                    }
                }
            }

            // Side by side, so that the form and its buttons fit a window
            // of the usual size.
            RowLayout {
                Layout.fillWidth: true
                Layout.topMargin: 10
                spacing: 8
                TextField {
                    id: viewTagsField
                    objectName: "viewTags"
                    Layout.fillWidth: true
                    Layout.preferredWidth: 1
                    placeholderText: qsTr("With all of these tags")
                    Material.roundedScale: theme.radius
                    onAccepted: viewEditor.save()
                }
                TextField {
                    id: viewSearchField
                    objectName: "viewSearch"
                    Layout.fillWidth: true
                    Layout.preferredWidth: 1
                    placeholderText: qsTr("With this text in it")
                    maximumLength: 600
                    Material.roundedScale: theme.radius
                    onAccepted: viewEditor.save()
                }
            }
        }
        }

        footer: Item {
            implicitHeight: viewClosing.implicitHeight + 20

            ColumnLayout {
                id: viewClosing
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: parent.top
                anchors.leftMargin: 24
                anchors.rightMargin: 24
                spacing: 8
                LayoutMirroring.enabled: win.rightToLeft
                LayoutMirroring.childrenInherit: true

                Label {
                    objectName: "viewProblem"
                    Layout.fillWidth: true
                    visible: text !== ""
                    text: viewEditor.problem
                    color: theme.colors.red
                    wrapMode: Text.Wrap
                }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8
                    Item { Layout.fillWidth: true }
                    Button {
                        objectName: "viewCancel"
                        text: qsTr("Cancel")
                        flat: true
                        Material.roundedScale: theme.radius
                        onClicked: viewEditor.close()
                    }
                    AccentButton {
                        id: viewSave
                        objectName: "viewSave"
                        text: qsTr("Save")
                        onClicked: viewEditor.save()
                    }
                }
            }
        }
    }

    // How long to hold a task's reminders: a short list, picked with the
    // arrows and Enter, or by its number.
    Popup {
        id: snoozeMenu
        objectName: "snooze"
        anchors.centerIn: Overlay.overlay
        width: Math.min(360, win.width - 64)
        modal: true
        focus: true
        padding: 12
        background: Rectangle {
            color: theme.background
            border.color: theme.colors.selection
            radius: theme.radius
        }
        property string taskId: ""
        property var options: []

        function openFor(id) {
            taskId = id
            options = backend.snoozeOptions(id)
            snoozeList.currentIndex = 0
            open()
        }
        function pick(row) {
            if (row < 0 || row >= options.length)
                return
            const minutes = options[row].minutes
            close()
            backend.snooze(taskId, minutes)
        }
        onOpened: snoozeList.forceActiveFocus()
        onClosed: matrix.forceActiveFocus()

        contentItem: ColumnLayout {
            spacing: 6
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            Label {
                Layout.fillWidth: true
                Layout.leftMargin: 8
                Layout.rightMargin: 8
                text: qsTr("Snooze its reminders")
                font.bold: true
            }
            ListView {
                id: snoozeList
                objectName: "snoozeList"
                Layout.fillWidth: true
                Layout.preferredHeight: contentHeight
                model: snoozeMenu.options
                focus: true
                interactive: false
                keyNavigationEnabled: true
                Keys.onReturnPressed: snoozeMenu.pick(currentIndex)
                Keys.onEnterPressed: snoozeMenu.pick(currentIndex)
                Keys.onSpacePressed: snoozeMenu.pick(currentIndex)
                // J and K move as the arrows do, and a number picks its row.
                Keys.onPressed: event => {
                    if (event.key === Qt.Key_J) {
                        incrementCurrentIndex()
                        event.accepted = true
                    } else if (event.key === Qt.Key_K) {
                        decrementCurrentIndex()
                        event.accepted = true
                    } else if (event.key >= Qt.Key_1 && event.key <= Qt.Key_9) {
                        snoozeMenu.pick(event.key - Qt.Key_1)
                        event.accepted = true
                    }
                }
                delegate: Rectangle {
                    id: snoozeRow
                    required property int index
                    required property var modelData
                    width: ListView.view.width
                    height: 38
                    radius: Math.min(4, theme.radius)
                    color: ListView.isCurrentItem ? Qt.tint(theme.background, Qt.rgba(theme.foreground.r, theme.foreground.g,
                                                                                    theme.foreground.b, 0.12))
                                                  : "transparent"
                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 12
                        anchors.rightMargin: 12
                        spacing: 12
                        Label {
                            // One width for every digit, so the names line up.
                            Layout.preferredWidth: 14
                            text: win.digits(snoozeRow.index + 1, translator.language)
                            color: theme.accent
                            font.bold: true
                        }
                        Label {
                            Layout.fillWidth: true
                            text: snoozeRow.modelData.label
                            elide: Text.ElideRight
                        }
                    }
                    MouseArea {
                        anchors.fill: parent
                        onClicked: snoozeMenu.pick(snoozeRow.index)
                    }
                }
            }
        }
    }

    // The command palette: every task still to do, and every command.
    Popup {
        id: commandPalette
        objectName: "palette"
        x: Math.round((win.width - width) / 2)
        y: 72
        width: Math.min(620, win.width - 64)
        modal: true
        focus: true
        padding: 12
        background: Rectangle {
            color: theme.background
            border.color: theme.colors.selection
            radius: theme.radius
        }
        // What runs once the palette has closed and handed the keyboard back.
        property var afterClose: null

        readonly property var commands: [
            { key: "new", label: qsTr("New task"), keys: "N" },
            { key: "newDetails", label: qsTr("New task with details"), keys: "Shift+N" },
            { key: "filterMatrix", label: qsTr("Filter matrix tasks"), keys: "Ctrl+F" },
            { key: "inspect", label: qsTr("View task details"), keys: "I" },
            { key: "saveLater", label: qsTr("Move to Saved"), keys: "B" },
            { key: "todayPick", label: qsTr("Add or remove from today"), keys: "F" },
            { key: "markUrgent", label: qsTr("Mark urgent"), keys: "U" },
            { key: "duplicate", label: qsTr("Duplicate task"), keys: "Ctrl+D" },
            { key: "share", label: qsTr("Share task"), keys: "Ctrl+Shift+C" },
            { key: "completed", label: backend.showCompleted ? qsTr("Hide completed tasks") : qsTr("Show completed tasks"), keys: "C" },
            { key: "import", label: qsTr("Import a backup"), keys: "Ctrl+O" },
            { key: "export", label: qsTr("Export a backup"), keys: "Ctrl+E" },
            { key: "archiveDone", label: qsTr("Archive the completed tasks"), keys: "" },
            { key: "matrix", label: qsTr("Show the matrix"), keys: "M" },
            { key: "saved", label: qsTr("Show saved items"), keys: "Shift+S" },
            { key: "archive", label: qsTr("Show the archive"), keys: "Shift+A" },
            { key: "trash", label: qsTr("Show the trash"), keys: "T" },
            { key: "sweep", label: qsTr("Weekly sweep"), keys: "W" },
            { key: "dashboard", label: qsTr("Show dashboard"), keys: "G" },
            { key: "views", label: qsTr("Smart views"), keys: "V" },
            { key: "newView", label: qsTr("New smart view"), keys: "" },
            { key: "emptyTrash", label: qsTr("Empty the trash"), keys: "" },
            { key: "timer", label: qsTr("Start or stop the timer"), keys: "S" },
            { key: "settings", label: qsTr("Settings"), keys: "Ctrl+," },
            { key: "syncNow", label: qsTr("Sync now"), keys: "" },
            { key: "syncHistory", label: qsTr("Sync history"), keys: "" },
            { key: "signIn", label: qsTr("Sign in to sync"), keys: "" },
            { key: "signOut", label: qsTr("Sign out"), keys: "" },
            { key: "reminders", label: backend.remindersOn ? qsTr("Turn reminders off") : qsTr("Turn reminders on"), keys: "" },
            { key: "closed", label: backend.remindWhenClosed ? qsTr("Remind only while GSD is open") : qsTr("Remind with GSD closed too"), keys: "" },
            { key: "help", label: qsTr("Show the shortcuts"), keys: "?" },
            { key: "quit", label: qsTr("Quit"), keys: "Q" }
        ]

        function refresh() {
            results.clear()
            const query = paletteField.text.trim().toLowerCase()
            for (const task of backend.find(paletteField.text)) {
                const detailParts = []
                if (task.saved)
                    detailParts.push(qsTr("Saved"))
                if (task.detail !== "")
                    detailParts.push(task.detail)
                results.append({ kind: "task", ref: task.id, label: task.title, detail: detailParts.join(" · "),
                                 quadrant: task.quadrant, saved: Boolean(task.saved), section: qsTr("Tasks") })
            }
            // A view is found by its name, once something is typed.
            if (query !== "")
                for (const view of backend.views) {
                    const name = win.viewLabel(view.id, view.name)
                    if (name.toLowerCase().includes(query))
                        results.append({ kind: "view", ref: view.id, label: name,
                                         detail: win.digits(view.count, translator.language),
                                         quadrant: -1, saved: false, section: qsTr("Views") })
                }
            for (const command of commands)
                // Reminding with the app closed is offered where it can be
                // arranged, and while there are reminders at all.
                if ((command.key !== "closed" || (backend.canRemindWhenClosed && backend.remindersOn))
                        // The sync's commands are the ones that fit: signing
                        // in while signed out, the others while signed in.
                        && (command.key !== "signIn" || (sync.available && !sync.signedIn && !sync.asking))
                        && (command.key !== "syncHistory" || (sync.available && (sync.signedIn || sync.historyCount > 0)))
                        && ((command.key !== "syncNow" && command.key !== "signOut") || sync.signedIn)
                        && (query === "" || command.label.toLowerCase().includes(query)))
                    results.append({ kind: "command", ref: command.key, label: command.label, detail: command.keys,
                                     quadrant: -1, saved: false, section: qsTr("Commands") })
            // A new search starts at the top of its results.
            paletteList.currentIndex = results.count > 0 ? 0 : -1
        }
        function run(row) {
            if (row < 0 || row >= results.count)
                return
            const entry = results.get(row)
            const kind = entry.kind, ref = entry.ref, isSaved = entry.saved
            afterClose = () => {
                if (kind === "task") {
                    if (isSaved) {
                        win.show(4)
                        savedPane.selectTask(ref)
                    } else {
                        win.mode = 0
                        backend.selectedId = ref
                        editor.openFor(ref)
                    }
                } else if (kind === "view") {
                    win.openView(ref)
                } else if (ref === "newDetails") {
                    win.openFullComposer(-1)
                } else if (ref === "filterMatrix") {
                    if (win.mode !== 0 && win.mode !== 3)
                        win.mode = 0
                    matrixSearchField.forceActiveFocus()
                } else if (ref === "inspect") {
                    if (backend.selectedId !== "")
                        taskDetailDialog.openFor(backend.selectedId)
                } else if (ref === "share") {
                    if (backend.selectedId !== "")
                        shareTaskDialog.openFor(backend.selectedId)
                } else if (ref === "saveLater") {
                    backend.moveToSaved(backend.selectedId)
                } else if (ref === "saved") {
                    win.show(4)
                } else if (ref === "todayPick") {
                    backend.toggleTodayPick(backend.selectedId)
                } else if (ref === "markUrgent") {
                    backend.markUrgent(backend.selectedId)
                } else if (ref === "duplicate") {
                    backend.duplicateTask(backend.selectedId)
                } else if (ref === "sweep") {
                    sweepDialog.openSweep()
                } else if (ref === "dashboard") {
                    dashboardDialog.open()
                } else if (ref === "views") {
                    viewMenu.open()
                } else if (ref === "newView") {
                    viewEditor.openFor("")
                } else if (ref === "new") {
                    win.mode = 0
                    captureField.forceActiveFocus()
                } else if (ref === "closed") {
                    backend.remindWhenClosed = !backend.remindWhenClosed
                } else if (ref === "timer") {
                    backend.toggleTimer(backend.selectedId)
                } else if (ref === "settings") {
                    settingsDialog.open()
                } else if (ref === "signIn") {
                    settingsDialog.openAt("sync")
                } else if (ref === "syncNow") {
                    sync.syncNow()
                } else if (ref === "syncHistory") {
                    syncHistoryDialog.open()
                } else if (ref === "signOut") {
                    sync.signOut()
                } else if (ref === "reminders") {
                    backend.remindersOn = !backend.remindersOn
                } else if (ref === "archiveDone") {
                    backend.archiveCompleted()
                } else if (ref === "matrix") {
                    win.show(0)
                } else if (ref === "archive") {
                    win.show(1)
                } else if (ref === "trash") {
                    win.show(2)
                } else if (ref === "emptyTrash") {
                    win.show(2)
                    win.emptyTrash()
                } else if (ref === "completed") {
                    backend.showCompleted = !backend.showCompleted
                } else if (ref === "import") {
                    win.startImport()
                } else if (ref === "export") {
                    win.startExport()
                } else if (ref === "help") {
                    help.open()
                } else if (ref === "quit") {
                    Qt.quit()
                }
            }
            close()
        }
        onAboutToShow: {
            afterClose = null
            paletteField.text = ""
            refresh()
        }
        onOpened: paletteField.forceActiveFocus()
        onClosed: {
            matrix.forceActiveFocus()
            const then = afterClose
            afterClose = null
            if (then)
                then()
        }

        ListModel { id: results }

        ColumnLayout {
            anchors.fill: parent
            spacing: 8
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            // The key that opened the palette closes it again.
            Shortcut { sequence: "Ctrl+K"; enabled: commandPalette.opened; onActivated: commandPalette.close() }

            TextField {
                id: paletteField
                objectName: "paletteField"
                Layout.fillWidth: true
                placeholderText: qsTr("Search tasks and commands")
                Material.roundedScale: theme.radius
                onTextChanged: commandPalette.refresh()
                onAccepted: commandPalette.run(paletteList.currentIndex)
                Keys.onDownPressed: paletteList.incrementCurrentIndex()
                Keys.onUpPressed: paletteList.decrementCurrentIndex()
            }

            ListView {
                id: paletteList
                objectName: "paletteList"
                Layout.fillWidth: true
                Layout.preferredHeight: Math.min(contentHeight, 380)
                clip: true
                model: results
                // Rows past the edge are not made ahead of time: the list
                // is rebuilt on every keystroke, under whatever was pending.
                cacheBuffer: 0
                boundsBehavior: Flickable.StopAtBounds
                section.property: "section"
                section.delegate: Label {
                    required property string section
                    width: ListView.view.width
                    topPadding: 8
                    bottomPadding: 4
                    leftPadding: 8
                    rightPadding: 8
                    text: section
                    color: win.muted
                    font.pixelSize: 12
                }
                delegate: Rectangle {
                    id: entry
                    required property int index
                    required property string label
                    required property string detail
                    required property int quadrant
                    width: ListView.view.width
                    height: 38
                    radius: Math.min(4, theme.radius)
                    color: ListView.isCurrentItem ? Qt.tint(theme.background, Qt.rgba(theme.foreground.r, theme.foreground.g,
                                                                                    theme.foreground.b, 0.12))
                                                  : "transparent"

                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 8
                        anchors.rightMargin: 8
                        spacing: 10

                        // A task wears its quadrant's color; a command has none.
                        Rectangle {
                            Layout.preferredWidth: 10
                            Layout.preferredHeight: 10
                            radius: 5
                            color: entry.quadrant >= 0 ? win.quadrantInks[entry.quadrant] : "transparent"
                        }
                        Label {
                            Layout.fillWidth: true
                            text: entry.label
                            elide: Text.ElideRight
                        }
                        Label {
                            text: entry.detail
                            color: win.muted
                            font.pixelSize: 12
                            elide: Text.ElideRight
                            Layout.maximumWidth: 220
                        }
                    }
                    MouseArea {
                        anchors.fill: parent
                        onClicked: commandPalette.run(entry.index)
                    }
                }
            }

            // A search that finds nothing says so.
            Label {
                objectName: "paletteEmpty"
                Layout.fillWidth: true
                visible: results.count === 0
                horizontalAlignment: Text.AlignHCenter
                topPadding: 12
                bottomPadding: 12
                text: qsTr("Nothing matches")
                color: win.muted
            }
        }
    }

    Popup {
        id: help
        objectName: "help"
        anchors.centerIn: Overlay.overlay
        // Taller than a small window, it scrolls.
        height: Math.min(implicitHeight, win.height - 48)
        modal: true
        focus: true
        padding: 24
        background: Rectangle {
            color: theme.background
            border.color: theme.colors.selection
            radius: theme.radius
        }

        contentItem: Flickable {
            implicitWidth: helpRows.implicitWidth
            implicitHeight: helpRows.implicitHeight
            contentHeight: helpRows.implicitHeight
            clip: true
            boundsBehavior: Flickable.StopAtBounds

        ColumnLayout {
            id: helpRows
            spacing: 8
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            Shortcut { sequence: "?"; enabled: help.opened; onActivated: help.close() }

            Repeater {
                model: [
                    { keys: "N", action: qsTr("Capture a new task") },
                    { keys: "Shift+N", action: qsTr("Open the full new-task form") },
                    { keys: "↑ ↓ ← →", action: qsTr("Move between tasks and quadrants") },
                    { keys: "Space", action: qsTr("Complete the task, or bring it back") },
                    { keys: "I", action: qsTr("View task details and tick subtasks") },
                    { keys: "Enter", action: qsTr("Edit the task") },
                    { keys: "Ctrl+S", action: qsTr("Save the task being edited") },
                    { keys: "1 2 3 4", action: qsTr("Move the task to a quadrant") },
                    { keys: "F", action: qsTr("Add or remove the task from today") },
                    { keys: "U", action: qsTr("Mark the task urgent") },
                    { keys: "B", action: qsTr("Move the incomplete task to Saved") },
                    { keys: "Ctrl+D", action: qsTr("Duplicate the task") },
                    { keys: "Ctrl+Shift+C", action: qsTr("Share or copy task details") },
                    { keys: "Delete", action: qsTr("Delete the task") },
                    { keys: "Z", action: qsTr("Snooze the task's reminders") },
                    { keys: "S", action: qsTr("Start or stop the task's timer") },
                    { keys: "A", action: qsTr("Archive the completed task") },
                    { keys: "Shift+S", action: qsTr("Show saved items") },
                    { keys: "Shift+A", action: qsTr("Show the archive") },
                    { keys: "T", action: qsTr("Show the trash") },
                    { keys: "W", action: qsTr("Weekly sweep") },
                    { keys: "G", action: qsTr("Show the dashboard") },
                    { keys: "V", action: qsTr("Smart views: open, pin, make and change them") },
                    { keys: "R", action: qsTr("Restore from Saved, the archive or the trash") },
                    { keys: "Ctrl+Z", action: qsTr("Undo") },
                    { keys: "Ctrl+Shift+Z", action: qsTr("Redo") },
                    { keys: "C", action: qsTr("Show or hide completed tasks") },
                    { keys: "Ctrl+F", action: qsTr("Filter tasks in the matrix or Saved") },
                    { keys: "Ctrl+K", action: qsTr("Search tasks and commands") },
                    { keys: "Ctrl+O", action: qsTr("Import a backup") },
                    { keys: "Ctrl+E", action: qsTr("Export a backup") },
                    { keys: "Ctrl+,", action: qsTr("Settings") },
                    { keys: "Esc", action: qsTr("Leave the capture bar, a view, the archive or the trash") },
                    { keys: "?", action: qsTr("Show or hide the shortcuts") },
                    { keys: "Q", action: qsTr("Quit") }
                ]
                delegate: RowLayout {
                    required property var modelData
                    spacing: 24

                    Label {
                        Layout.preferredWidth: 120
                        text: modelData.keys
                        color: theme.accent
                        font.bold: true
                    }
                    Label { text: modelData.action }
                }
            }
        }
        }
    }

    // Edit short notes and links on a Saved item.
    Dialog {
        id: savedNotesDialog
        objectName: "savedNotesDialog"
        anchors.centerIn: Overlay.overlay
        width: Math.min(500, win.width - 48)
        modal: true
        focus: true
        title: qsTr("Notes")
        Material.roundedScale: theme.radius
        background: Rectangle {
            color: theme.background
            border.color: theme.colors.selection
            radius: theme.radius
        }

        property string taskId: ""
        property string taskTitle: ""
        property string problemText: ""

        function openFor(id, itemTitle, note) {
            taskId = id
            taskTitle = itemTitle
            savedNotesField.text = note
            problemText = ""
            open()
        }
        function save() {
            problemText = backend.saveSavedNotes(taskId, savedNotesField.text)
            if (problemText === "")
                close()
        }
        onOpened: savedNotesField.forceActiveFocus()
        onClosed: matrix.forceActiveFocus()

        contentItem: ColumnLayout {
            spacing: 10
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            Shortcut {
                sequences: ["Ctrl+Return", "Ctrl+Enter", "Ctrl+S"]
                enabled: savedNotesDialog.opened
                onActivated: savedNotesDialog.save()
            }

            Label {
                Layout.fillWidth: true
                text: savedNotesDialog.taskTitle
                font.bold: true
                wrapMode: Text.Wrap
            }
            TextArea {
                id: savedNotesField
                objectName: "savedNotesField"
                Layout.fillWidth: true
                Layout.preferredHeight: 140
                placeholderText: qsTr("Notes and links")
                wrapMode: TextEdit.Wrap
                Material.roundedScale: theme.radius
            }
            Label {
                objectName: "savedNotesCount"
                Layout.fillWidth: true
                text: qsTr("%1 of 600 characters").arg(win.digits(savedNotesField.text.trim().length, translator.language))
                color: savedNotesField.text.trim().length > 600 ? (theme.colors.red || theme.accent) : win.muted
                font.pixelSize: 12
            }
            Label {
                Layout.fillWidth: true
                visible: savedNotesDialog.problemText !== ""
                text: savedNotesDialog.problemText
                color: theme.colors.red || theme.accent
                font.pixelSize: 12
                wrapMode: Text.Wrap
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                Item { Layout.fillWidth: true }
                Button {
                    text: qsTr("Cancel")
                    flat: true
                    Material.roundedScale: theme.radius
                    onClicked: savedNotesDialog.close()
                }
                AccentButton {
                    objectName: "savedNotesSave"
                    text: qsTr("Save")
                    enabled: savedNotesField.text.trim().length <= 600
                    onClicked: savedNotesDialog.save()
                }
            }
        }
    }

    // Return a Saved item to the matrix after reviewing its quadrant and optional due date.
    Dialog {
        id: savedReturnDialog
        objectName: "savedReturnDialog"
        anchors.centerIn: Overlay.overlay
        width: Math.min(500, win.width - 48)
        modal: true
        focus: true
        title: qsTr("Return to matrix")
        Material.roundedScale: theme.radius
        background: Rectangle {
            color: theme.background
            border.color: theme.colors.selection
            radius: theme.radius
        }

        property string taskId: ""
        property string taskTitle: ""
        property int chosenQuadrant: 0
        property string problemText: ""

        function openFor(id, itemTitle, quadrant, dueDate, dueTime) {
            taskId = id
            taskTitle = itemTitle
            chosenQuadrant = quadrant
            returnDateField.text = dueDate
            returnTimeField.text = dueTime
            problemText = ""
            open()
        }
        function apply() {
            problemText = backend.returnSavedToMatrix(taskId, chosenQuadrant, returnDateField.text, returnTimeField.text)
            if (problemText === "")
                close()
        }
        onOpened: returnDateField.forceActiveFocus()
        onClosed: matrix.forceActiveFocus()

        contentItem: ColumnLayout {
            spacing: 10
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            Label {
                Layout.fillWidth: true
                text: savedReturnDialog.taskTitle
                font.bold: true
                wrapMode: Text.Wrap
            }
            Label {
                Layout.fillWidth: true
                text: qsTr("Review the quadrant and optional due date before returning this item to the matrix.")
                color: win.muted
                font.pixelSize: 12
                wrapMode: Text.Wrap
            }
            Flow {
                Layout.fillWidth: true
                spacing: 8
                Repeater {
                    model: 4
                    delegate: Chip {
                        required property int index
                        objectName: "savedReturnQuadrant-" + index
                        text: win.quadrantNames[index]
                        on: savedReturnDialog.chosenQuadrant === index
                        onClicked: savedReturnDialog.chosenQuadrant = index
                    }
                }
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: 10
                TextField {
                    id: returnDateField
                    objectName: "savedReturnDate"
                    Layout.fillWidth: true
                    placeholderText: qsTr("Due date")
                    maximumLength: 10
                    Material.roundedScale: theme.radius
                    onAccepted: savedReturnDialog.apply()
                    Keys.onUpPressed: text = backend.shiftDate(text, 1)
                    Keys.onDownPressed: text = backend.shiftDate(text, -1)
                }
                TextField {
                    id: returnTimeField
                    objectName: "savedReturnTime"
                    Layout.preferredWidth: 110
                    placeholderText: qsTr("Time")
                    maximumLength: 5
                    Material.roundedScale: theme.radius
                    onAccepted: savedReturnDialog.apply()
                }
            }
            Flow {
                Layout.fillWidth: true
                spacing: 8
                Chip {
                    text: qsTr("No date")
                    on: returnDateField.text.trim() === ""
                    onClicked: { returnDateField.text = ""; returnTimeField.text = "" }
                }
                Chip {
                    text: qsTr("Today")
                    on: returnDateField.text.trim() === backend.duePresets[0]
                    onClicked: returnDateField.text = backend.duePresets[0]
                }
                Chip {
                    text: qsTr("This week")
                    on: returnDateField.text.trim() === backend.duePresets[1]
                    onClicked: returnDateField.text = backend.duePresets[1]
                }
            }
            Label {
                objectName: "savedReturnProblem"
                Layout.fillWidth: true
                visible: savedReturnDialog.problemText !== ""
                text: savedReturnDialog.problemText
                color: theme.colors.red || theme.accent
                font.pixelSize: 12
                wrapMode: Text.Wrap
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                Item { Layout.fillWidth: true }
                Button {
                    text: qsTr("Cancel")
                    flat: true
                    Material.roundedScale: theme.radius
                    onClicked: savedReturnDialog.close()
                }
                AccentButton {
                    objectName: "savedReturnSave"
                    text: qsTr("Add to matrix")
                    onClicked: savedReturnDialog.apply()
                }
            }
        }
    }

    SweepDialog {
        id: sweepDialog
        anchors.centerIn: Overlay.overlay
        width: Math.min(540, win.width - 48)
        height: Math.min(implicitHeight, win.height - 48)
        rightToLeft: win.rightToLeft
        quadrantInks: win.quadrantInks
        quadrantNames: win.quadrantNames
        onPickTopThree: {
            win.show(0)
            todayStrip.expanded = true
        }
        onClosed: matrix.forceActiveFocus()
    }

    DashboardDialog {
        id: dashboardDialog
        anchors.centerIn: Overlay.overlay
        width: Math.min(680, win.width - 48)
        height: Math.min(implicitHeight, win.height - 48)
        rightToLeft: win.rightToLeft
        quadrantInks: win.quadrantInks
        quadrantNames: win.quadrantNames
        onOpenOverdue: win.openView("overdue")
        onOpenSweep: sweepDialog.openSweep()
        onOpenTask: taskId => {
            win.show(0)
            backend.selectedId = taskId
            editor.openFor(taskId)
        }
        onClosed: matrix.forceActiveFocus()
    }

    TaskActionMenu {
        id: taskActionMenu
        parent: Overlay.overlay
        rightToLeft: win.rightToLeft
        quadrantNames: win.quadrantNames
        quadrantInks: win.quadrantInks
        onViewDetails: taskId => taskDetailDialog.openFor(taskId)
        onEditTask: taskId => editor.openFor(taskId)
        onSnoozeTask: taskId => snoozeMenu.openFor(taskId)
        onShareTask: taskId => shareTaskDialog.openFor(taskId)
        onReturnFocus: matrix.forceActiveFocus()
    }

    TaskDetailDialog {
        id: taskDetailDialog
        anchors.centerIn: Overlay.overlay
        width: Math.min(560, win.width - 48)
        height: Math.min(implicitHeight, win.height - 48)
        rightToLeft: win.rightToLeft
        quadrantNames: win.quadrantNames
        quadrantHints: win.quadrantHints
        quadrantInks: win.quadrantInks
        clock: win.clock
        onEditTask: taskId => editor.openFor(taskId)
        onShareTask: taskId => shareTaskDialog.openFor(taskId)
        onClosed: matrix.forceActiveFocus()
    }

    ShareTaskDialog {
        id: shareTaskDialog
        anchors.centerIn: Overlay.overlay
        width: Math.min(520, win.width - 48)
        rightToLeft: win.rightToLeft
        onClosed: matrix.forceActiveFocus()
    }
}
