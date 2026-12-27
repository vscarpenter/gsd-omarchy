import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// Task detail inspector matching the web app's TaskDetailSheet: shows full
// description with clickable links, due/repeat/reminder/time metadata, tags,
// interactive subtask checkboxes, dependencies, and task-level actions.
Dialog {
    id: detail
    objectName: "taskDetailDialog"
    modal: true
    focus: true
    title: task.id !== undefined ? dashTitle(task.quadrant || 0) : qsTr("Task details")
    Material.roundedScale: theme.radius
    background: Rectangle {
        color: theme.background
        border.color: theme.colors.selection
        radius: theme.radius
    }

    required property bool rightToLeft
    required property var quadrantNames
    required property var quadrantHints
    required property var quadrantInks
    required property double clock

    signal editTask(string taskId)
    signal shareTask(string taskId)

    readonly property var task: backend.inspectedTask
    readonly property color muted: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.62)
    readonly property var repeatNames: ({
        none: qsTr("Does not repeat"),
        daily: qsTr("Daily"),
        weekly: qsTr("Weekly"),
        monthly: qsTr("Monthly")
    })

    function dashTitle(q) {
        return quadrantNames[q] + " · " + quadrantHints[q]
    }
    function openFor(id) {
        backend.inspectedId = id
        if (backend.inspectedTask.id !== undefined) {
            detailFlick.contentY = 0
            open()
        }
    }
    function elapsedText(sinceMs, nowMs) {
        const run = Math.max(0, Math.floor((nowMs - sinceMs) / 1000))
        const two = n => (n < 10 ? "0" : "") + n
        return Math.floor(run / 3600) + ":" + two(Math.floor(run % 3600 / 60)) + ":" + two(run % 60)
    }

    onTaskChanged: {
        if (opened && task.id === undefined)
            close()
    }
    onOpened: editBtn.forceActiveFocus()
    onClosed: backend.inspectedId = ""

    contentItem: Flickable {
        id: detailFlick
        implicitHeight: detailRows.implicitHeight
        contentHeight: detailRows.implicitHeight
        clip: true
        boundsBehavior: Flickable.StopAtBounds

        ScrollBar.vertical: ScrollBar {
            parent: detailFlick.parent
            anchors.top: detailFlick.top
            anchors.bottom: detailFlick.bottom
            anchors.left: detailFlick.right
            anchors.leftMargin: 6
            policy: detailFlick.contentHeight > detailFlick.height ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff
        }

        ColumnLayout {
            id: detailRows
            width: detailFlick.width
            spacing: 12
            LayoutMirroring.enabled: detail.rightToLeft
            LayoutMirroring.childrenInherit: true

            Shortcut { sequence: "I"; enabled: detail.opened; onActivated: detail.close() }
            Shortcut {
                sequence: "E"
                enabled: detail.opened && detail.task.id !== undefined
                onActivated: {
                    const id = detail.task.id
                    detail.close()
                    detail.editTask(id)
                }
            }

            // Title & status badges
            RowLayout {
                Layout.fillWidth: true
                spacing: 10

                Rectangle {
                    Layout.preferredWidth: 10
                    Layout.preferredHeight: 10
                    radius: 5
                    color: detail.quadrantInks[detail.task.quadrant || 0]
                }
                Label {
                    objectName: "detailTitle"
                    Layout.fillWidth: true
                    text: detail.task.title || ""
                    font.pixelSize: 18
                    font.bold: true
                    font.strikeout: Boolean(detail.task.completed)
                    opacity: detail.task.completed ? 0.65 : 1
                    wrapMode: Text.Wrap
                }
            }

            // Description & clickable links
            Label {
                objectName: "detailNote"
                Layout.fillWidth: true
                visible: (detail.task.note || "") !== ""
                text: detail.task.note || ""
                color: detail.muted
                font.pixelSize: 13
                wrapMode: Text.Wrap
            }
            Flow {
                Layout.fillWidth: true
                visible: (detail.task.links || []).length > 0
                spacing: 8
                Repeater {
                    model: detail.task.links || []
                    delegate: Label {
                        required property string modelData
                        text: "↗ " + modelData
                        color: theme.accent
                        font.pixelSize: 12
                        font.underline: linkArea.containsMouse
                        MouseArea {
                            id: linkArea
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: Qt.openUrlExternally(parent.modelData)
                        }
                    }
                }
            }

            // Metadata grid: Due, Repeats, Reminder, Time
            GridLayout {
                Layout.fillWidth: true
                columns: 2
                columnSpacing: 16
                rowSpacing: 8
                uniformCellWidths: true

                ColumnLayout {
                    Layout.fillWidth: true
                    visible: Boolean(detail.task.hasDue)
                    spacing: 2
                    Label { text: qsTr("Due"); color: detail.muted; font.pixelSize: 11 }
                    Label {
                        Layout.fillWidth: true
                        text: backend.describeDue(detail.task.dueDate || "", detail.task.dueTime || "", translator.language)
                        color: (detail.task.dueDays || 0) < 0 && !detail.task.completed
                                   ? (theme.colors.red || theme.accent) : theme.foreground
                        font.pixelSize: 13
                        font.bold: (detail.task.dueDays || 0) <= 0 && !detail.task.completed
                        wrapMode: Text.Wrap
                    }
                }
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 2
                    Label { text: qsTr("Repeats"); color: detail.muted; font.pixelSize: 11 }
                    Label {
                        text: detail.repeatNames[detail.task.recurrence || "none"] || qsTr("Does not repeat")
                        font.pixelSize: 13
                    }
                }
                ColumnLayout {
                    Layout.fillWidth: true
                    visible: Boolean(detail.task.hasDue)
                    spacing: 2
                    Label { text: qsTr("Reminders"); color: detail.muted; font.pixelSize: 11 }
                    Label {
                        text: detail.task.reminderText || ""
                        font.pixelSize: 13
                    }
                }
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 2
                    Label { text: qsTr("Tracked"); color: detail.muted; font.pixelSize: 11 }
                    RowLayout {
                        spacing: 8
                        Label {
                            text: (detail.task.runningSinceMs || 0) > 0
                                      ? detail.elapsedText(detail.task.runningSinceMs, detail.clock)
                                      : (detail.task.trackedMinutes || 0) > 0
                                            ? backend.formatMinutes(detail.task.trackedMinutes, translator.language)
                                            : "0m"
                            font.pixelSize: 13
                            font.bold: (detail.task.runningSinceMs || 0) > 0
                        }
                        Label {
                            visible: (detail.task.estimateMinutes || 0) > 0
                            text: "/ " + backend.formatMinutes(detail.task.estimateMinutes || 0, translator.language)
                            color: detail.muted
                            font.pixelSize: 12
                        }
                        Chip {
                            objectName: "detailTimerBtn"
                            visible: !detail.task.completed || (detail.task.runningSinceMs || 0) > 0
                            text: (detail.task.runningSinceMs || 0) > 0 ? qsTr("Stop timer") : qsTr("Start timer")
                            on: (detail.task.runningSinceMs || 0) > 0
                            onClicked: backend.toggleTimer(detail.task.id)
                        }
                    }
                }
            }

            // Tags
            Flow {
                Layout.fillWidth: true
                visible: (detail.task.tags || []).length > 0
                spacing: 6
                Repeater {
                    model: detail.task.tags || []
                    delegate: Rectangle {
                        required property string modelData
                        implicitWidth: tagText.implicitWidth + 16
                        implicitHeight: 24
                        radius: Math.min(12, theme.radius + 8)
                        color: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.08)
                        Label {
                            id: tagText
                            anchors.centerIn: parent
                            text: "#" + parent.modelData
                            color: detail.muted
                            font.pixelSize: 12
                        }
                    }
                }
            }

            // Interactive Subtasks
            ColumnLayout {
                Layout.fillWidth: true
                visible: (detail.task.subtasks || []).length > 0
                spacing: 4

                RowLayout {
                    Layout.fillWidth: true
                    Label { text: qsTr("Subtasks"); font.bold: true }
                    Item { Layout.fillWidth: true }
                    Label {
                        objectName: "detailSubtaskSummary"
                        text: qsTr("%1 of %2 complete")
                                  .arg(Number(detail.task.subtasksDone || 0).toLocaleString(Qt.locale(), 'f', 0))
                                  .arg(Number((detail.task.subtasks || []).length).toLocaleString(Qt.locale(), 'f', 0))
                        color: detail.muted
                        font.pixelSize: 12
                    }
                }
                Repeater {
                    model: detail.task.subtasks || []
                    delegate: CheckBox {
                        id: subCheck
                        required property int index
                        required property var modelData
                        objectName: "detailSubtask-" + index
                        Layout.fillWidth: true
                        implicitHeight: 34
                        text: modelData.title
                        checked: Boolean(modelData.completed)
                        font.strikeout: Boolean(modelData.completed)
                        onClicked: backend.toggleSubtask(detail.task.id, modelData.id)
                    }
                }
            }

            // Dependencies
            ColumnLayout {
                Layout.fillWidth: true
                visible: (detail.task.dependencies || []).length > 0
                spacing: 4

                Label { text: qsTr("Blocked by"); font.bold: true }
                Repeater {
                    model: detail.task.dependencies || []
                    delegate: RowLayout {
                        required property var modelData
                        Layout.fillWidth: true
                        spacing: 8
                        Label {
                            Layout.fillWidth: true
                            text: modelData.title
                            font.strikeout: Boolean(modelData.completed)
                            elide: Text.ElideRight
                        }
                        Label {
                            visible: Boolean(modelData.available)
                            text: modelData.completed ? qsTr("Completed") : qsTr("To do")
                            color: detail.muted
                            font.pixelSize: 12
                        }
                    }
                }
            }
            Label {
                Layout.fillWidth: true
                visible: (detail.task.blocking || []).length > 0
                text: qsTr("Blocking: %1").arg((detail.task.blocking || []).join(", "))
                color: detail.muted
                font.pixelSize: 12
                wrapMode: Text.Wrap
            }
        }
    }

    footer: Item {
        implicitHeight: detailFooter.implicitHeight + 20
        RowLayout {
            id: detailFooter
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.leftMargin: 24
            anchors.rightMargin: 24
            spacing: 6
            LayoutMirroring.enabled: detail.rightToLeft
            LayoutMirroring.childrenInherit: true

            Button {
                objectName: "detailDeleteBtn"
                text: qsTr("Delete")
                flat: true
                Material.foreground: theme.colors.red || theme.accent
                Material.roundedScale: theme.radius
                onClicked: {
                    const id = detail.task.id
                    detail.close()
                    backend.remove(id)
                }
            }
            Button {
                objectName: "detailSaveBtn"
                visible: !detail.task.completed && !detail.task.saved
                text: qsTr("Move to Saved")
                flat: true
                Material.roundedScale: theme.radius
                onClicked: {
                    const id = detail.task.id
                    detail.close()
                    backend.moveToSaved(id)
                }
            }
            Button {
                objectName: "detailShareBtn"
                text: qsTr("Share…")
                flat: true
                Material.roundedScale: theme.radius
                onClicked: {
                    const id = detail.task.id
                    detail.close()
                    detail.shareTask(id)
                }
            }
            Button {
                objectName: "detailCompleteBtn"
                visible: !detail.task.saved
                text: detail.task.completed ? qsTr("Mark not done") : qsTr("Mark done")
                flat: true
                Material.roundedScale: theme.radius
                onClicked: {
                    const id = detail.task.id
                    detail.close()
                    backend.toggleCompleted(id)
                }
            }
            Item { Layout.fillWidth: true }
            Button {
                text: qsTr("Close")
                flat: true
                Material.roundedScale: theme.radius
                onClicked: detail.close()
            }
            AccentButton {
                id: editBtn
                objectName: "detailEditBtn"
                text: qsTr("Edit task")
                onClicked: {
                    const id = detail.task.id
                    detail.close()
                    detail.editTask(id)
                }
            }
        }
    }
}
