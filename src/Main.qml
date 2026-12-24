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
    readonly property bool typing: captureField.activeFocus || editor.opened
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

    Connections {
        target: backend
        function onNotice(text) {
            notice.text = text
            noticeTimer.restart()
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
                    elide: Text.ElideRight
                    // The first run has nothing to show, so it says how to begin.
                    readonly property string resting: backend.taskCount === 0 ? qsTr("Press N to capture your first task") : ""
                    text: resting
                    color: win.muted
                    Timer {
                        id: noticeTimer
                        interval: 6000
                        onTriggered: notice.text = Qt.binding(() => notice.resting)
                    }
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
