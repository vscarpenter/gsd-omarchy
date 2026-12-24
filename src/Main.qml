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
    readonly property bool typing: captureField.activeFocus || editor.opened || commandPalette.opened || importDialog.opened
    // Nothing else opens over a dialog that is waiting for an answer.
    readonly property bool asking: editor.opened || importDialog.opened

    function startImport() {
        captureProblem.text = ""
        backend.chooseImport()
    }
    function startExport() {
        captureProblem.text = ""
        backend.chooseExport()
    }
    readonly property bool hasSelection: backend.selectedId !== ""

    Shortcut { sequence: "?"; enabled: !win.typing; onActivated: help.opened ? help.close() : help.open() }
    Shortcut { sequence: "Q"; enabled: !win.typing; onActivated: Qt.quit() }
    Shortcut { sequence: "N"; enabled: !win.typing; onActivated: captureField.forceActiveFocus() }
    Shortcut { sequence: "Space"; enabled: !win.typing && win.hasSelection; onActivated: backend.toggleCompleted(backend.selectedId) }
    Shortcut { sequences: ["Return", "Enter", "E"]; enabled: !win.typing && win.hasSelection; onActivated: editor.openFor(backend.selectedId) }
    Shortcut { sequences: ["Delete", "D"]; enabled: !win.typing && win.hasSelection; onActivated: backend.remove(backend.selectedId) }
    Shortcut { sequence: "C"; enabled: !win.typing; onActivated: backend.showCompleted = !backend.showCompleted }
    Shortcut { sequences: ["Up", "K"]; enabled: !win.typing; onActivated: backend.moveSelection(0, -1) }
    Shortcut { sequences: ["Down", "J"]; enabled: !win.typing; onActivated: backend.moveSelection(0, 1) }
    // Left and right follow the screen, so they swap when the window mirrors.
    Shortcut { sequences: ["Left", "H"]; enabled: !win.typing; onActivated: backend.moveSelection(win.rightToLeft ? 1 : -1, 0) }
    Shortcut { sequences: ["Right", "L"]; enabled: !win.typing; onActivated: backend.moveSelection(win.rightToLeft ? -1 : 1, 0) }
    Shortcut { sequence: "1"; enabled: !win.typing && win.hasSelection; onActivated: backend.moveToQuadrant(backend.selectedId, 0) }
    Shortcut { sequence: "2"; enabled: !win.typing && win.hasSelection; onActivated: backend.moveToQuadrant(backend.selectedId, 1) }
    Shortcut { sequence: "3"; enabled: !win.typing && win.hasSelection; onActivated: backend.moveToQuadrant(backend.selectedId, 2) }
    Shortcut { sequence: "4"; enabled: !win.typing && win.hasSelection; onActivated: backend.moveToQuadrant(backend.selectedId, 3) }
    // In a text field these two belong to the text.
    Shortcut { sequences: [StandardKey.Undo]; enabled: !win.typing && backend.canUndo; onActivated: backend.undo() }
    Shortcut { sequences: [StandardKey.Redo]; enabled: !win.typing && backend.canRedo; onActivated: backend.redo() }
    Shortcut { sequences: ["Ctrl+Return", "Ctrl+Enter", "Ctrl+S"]; enabled: editor.opened; onActivated: editor.save() }
    Shortcut { sequence: "Ctrl+K"; enabled: !win.asking; onActivated: commandPalette.opened ? commandPalette.close() : commandPalette.open() }
    Shortcut { sequence: "/"; enabled: !win.typing; onActivated: commandPalette.open() }
    Shortcut { sequence: "Ctrl+O"; enabled: !win.asking && !commandPalette.opened; onActivated: win.startImport() }
    Shortcut { sequence: "Ctrl+E"; enabled: !win.asking && !commandPalette.opened; onActivated: win.startExport() }

    Connections {
        target: backend
        function onNotice(text) {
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

            // The capture bar: one line in, one task out.
            RowLayout {
                Layout.fillWidth: true
                spacing: 12

                TextField {
                    id: captureField
                    objectName: "capture"
                    Layout.fillWidth: true
                    placeholderText: qsTr("Capture a task: !! for urgent and important, ! urgent, * important, #tag")
                    Material.roundedScale: theme.radius
                    readonly property var parsed: backend.preview(text)
                    onTextEdited: captureProblem.text = ""
                    onAccepted: {
                        if (text.trim() === "")
                            return
                        captureProblem.text = backend.capture(text)
                        // The text stays put when it was refused, and the
                        // field keeps the keyboard for the next task.
                        if (captureProblem.text === "")
                            clear()
                    }
                    Keys.onEscapePressed: matrix.forceActiveFocus()
                }

                // Where the task will land, as it is typed.
                Label {
                    objectName: "captureQuadrant"
                    Layout.minimumWidth: 96
                    horizontalAlignment: Text.AlignHCenter
                    readonly property bool resting: captureField.text.trim() === ""
                    text: resting ? qsTr("Auto") : win.quadrantNames[captureField.parsed.quadrant]
                    color: resting ? win.muted : win.quadrantInks[captureField.parsed.quadrant]
                    font.bold: !resting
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

            GridLayout {
                Layout.fillWidth: true
                Layout.fillHeight: true
                columns: 2
                rowSpacing: 12
                columnSpacing: 12
                uniformCellWidths: true
                uniformCellHeights: true

                Repeater {
                    model: 4
                    delegate: QuadrantPane {
                        required property int index
                        objectName: "pane" + index
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        tasks: backend.quadrants[index]
                        title: win.quadrantNames[index]
                        hint: win.quadrantHints[index]
                        ink: win.quadrantInks[index]
                        onEdit: taskId => editor.openFor(taskId)
                    }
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
                        onTriggered: notice.text = Qt.binding(() => notice.resting)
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
                Label {
                    text: qsTr("? for shortcuts")
                    color: win.muted
                }
            }
        }
    }

    Dialog {
        id: editor
        objectName: "editor"
        anchors.centerIn: Overlay.overlay
        modal: true
        title: qsTr("Edit task")
        Material.roundedScale: theme.radius
        // Material's own dialog background leaves the content see-through
        // with a custom window color.
        background: Rectangle {
            color: theme.background
            border.color: theme.colors.selection
            radius: theme.radius
        }
        property string taskId: ""

        function openFor(id) {
            const task = backend.task(id)
            if (task.id === undefined)
                return
            taskId = id
            titleField.text = task.title
            noteField.text = task.note
            urgentBox.checked = task.urgent
            importantBox.checked = task.important
            tagsField.text = task.tags
            editorProblem.text = ""
            open()
        }
        function save() {
            editorProblem.text = backend.save(taskId, titleField.text, noteField.text, urgentBox.checked,
                                              importantBox.checked, tagsField.text)
            if (editorProblem.text === "")
                close()
        }
        onOpened: titleField.forceActiveFocus()
        onClosed: matrix.forceActiveFocus()

        ColumnLayout {
            implicitWidth: 460
            spacing: 12
            // A popup is not an Item and doesn't inherit the window's
            // mirroring, so its content opts in.
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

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
                Layout.preferredHeight: 110
                placeholderText: qsTr("Note")
                wrapMode: TextEdit.Wrap
                Material.roundedScale: theme.radius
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
                spacing: 8

                Item { Layout.fillWidth: true }
                Button {
                    text: qsTr("Cancel")
                    flat: true
                    Material.roundedScale: theme.radius
                    onClicked: editor.close()
                }
                Button {
                    id: saveButton
                    objectName: "editorSave"
                    text: qsTr("Save")
                    highlighted: true
                    Material.roundedScale: theme.radius
                    onClicked: editor.save()
                    // A highlighted button colors its caption by Material's own
                    // rule, not Material.foreground, so it can't read on every accent.
                    contentItem: Label {
                        text: saveButton.text
                        font: saveButton.font
                        color: theme.accentForeground
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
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
                visible: importDialog.pending.leftOut === true
                text: qsTr("Its smart views and settings will be left out: this app does not have them yet.")
                wrapMode: Text.Wrap
            }
            Label {
                Layout.fillWidth: true
                Layout.topMargin: 6
                text: qsTr("Merge adds them beside the tasks you have.")
                wrapMode: Text.Wrap
            }
            Label {
                objectName: "importReplaceNote"
                Layout.fillWidth: true
                text: importDialog.pending.replaceRefused === true
                      ? qsTr("Replace is not offered: nothing in this file can be restored.")
                      : qsTr("Replace makes this app match the file. %Ln tasks that are here and not in it will be removed.",
                             "", importDialog.pending.removes || 0)
                color: (importDialog.pending.removes || 0) > 0 ? (theme.colors.red || theme.accent) : theme.foreground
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
                    enabled: importDialog.pending.replaceRefused !== true
                    Material.roundedScale: theme.radius
                    onClicked: backend.applyImport(true)
                }
                Button {
                    id: mergeButton
                    objectName: "importMerge"
                    text: qsTr("Merge")
                    highlighted: true
                    Material.roundedScale: theme.radius
                    onClicked: backend.applyImport(false)
                    contentItem: Label {
                        text: mergeButton.text
                        font: mergeButton.font
                        color: theme.accentForeground
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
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
            { key: "completed", label: backend.showCompleted ? qsTr("Hide completed tasks") : qsTr("Show completed tasks"), keys: "C" },
            { key: "import", label: qsTr("Import a backup"), keys: "Ctrl+O" },
            { key: "export", label: qsTr("Export a backup"), keys: "Ctrl+E" },
            { key: "help", label: qsTr("Show the shortcuts"), keys: "?" },
            { key: "quit", label: qsTr("Quit"), keys: "Q" }
        ]

        function refresh() {
            results.clear()
            const query = paletteField.text.trim().toLowerCase()
            for (const task of backend.find(paletteField.text))
                results.append({ kind: "task", ref: task.id, label: task.title, detail: task.detail,
                                 quadrant: task.quadrant, section: qsTr("Tasks") })
            for (const command of commands)
                if (query === "" || command.label.toLowerCase().includes(query))
                    results.append({ kind: "command", ref: command.key, label: command.label, detail: command.keys,
                                     quadrant: -1, section: qsTr("Commands") })
            // A new search starts at the top of its results.
            paletteList.currentIndex = results.count > 0 ? 0 : -1
        }
        function run(row) {
            if (row < 0 || row >= results.count)
                return
            const entry = results.get(row)
            const kind = entry.kind, ref = entry.ref
            afterClose = () => {
                if (kind === "task") {
                    backend.selectedId = ref
                    editor.openFor(ref)
                } else if (ref === "new") {
                    captureField.forceActiveFocus()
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
        modal: true
        focus: true
        padding: 24
        background: Rectangle {
            color: theme.background
            border.color: theme.colors.selection
            radius: theme.radius
        }

        ColumnLayout {
            spacing: 8
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            Repeater {
                model: [
                    { keys: "N", action: qsTr("Capture a new task") },
                    { keys: "↑ ↓ ← →", action: qsTr("Move between tasks and quadrants") },
                    { keys: "Space", action: qsTr("Complete the task, or bring it back") },
                    { keys: "Enter", action: qsTr("Edit the task") },
                    { keys: "1 2 3 4", action: qsTr("Move the task to a quadrant") },
                    { keys: "Delete", action: qsTr("Delete the task") },
                    { keys: "Ctrl+Z", action: qsTr("Undo") },
                    { keys: "Ctrl+Shift+Z", action: qsTr("Redo") },
                    { keys: "C", action: qsTr("Show or hide completed tasks") },
                    { keys: "Ctrl+K", action: qsTr("Search tasks and commands") },
                    { keys: "Ctrl+O", action: qsTr("Import a backup") },
                    { keys: "Ctrl+E", action: qsTr("Export a backup") },
                    { keys: "Esc", action: qsTr("Leave the capture bar") },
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
