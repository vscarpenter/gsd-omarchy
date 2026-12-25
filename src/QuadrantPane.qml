import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// One quadrant of the matrix: its name, how many tasks are still to do, and
// the tasks themselves.
Rectangle {
    id: pane

    required property var tasks
    // The time by the app's clock, for a timer that runs, and whether
    // to count its seconds: the window keeps both.
    property double clock: 0
    property bool precise: true
    // How long a timer has run, as hours, minutes and, when they are
    // counted, seconds.
    function elapsed(since, now, seconds) {
        const run = Math.max(0, Math.floor((now - since) / 1000))
        const two = n => (n < 10 ? "0" : "") + n
        const upTo = Math.floor(run / 3600) + ":" + two(Math.floor(run % 3600 / 60))
        return seconds ? upTo + ":" + two(run % 60) : upTo
    }
    required property string title
    required property string hint
    // The quadrant's own color. It marks the header and the completion disc;
    // everything else stays in the desktop theme's colors.
    required property color ink
    // A list that mixes the quadrants gives the four colors, and each
    // task's disc takes its own.
    property var inks: []
    property string emptyText: qsTr("Nothing here")
    // The number in the header: the tasks still to do, or, for a list
    // that may be of completed ones, every task in it.
    property bool countsAll: false
    signal edit(string taskId)

    // Takes the language so the digits follow a switch of it.
    function digits(count, language) {
        return count.toLocaleString(Qt.locale(), 'f', 0)
    }

    readonly property var repeatNames: ({ daily: qsTr("Daily"), weekly: qsTr("Weekly"), monthly: qsTr("Monthly") })

    // How far off a due date is, with its time of day when it has one. What
    // is overdue only says so. Takes the language as digits() does.
    // Until when a task's reminders are held: the time when that is today,
    // and the day otherwise. Takes the language as digits() does.
    function snoozeText(until, language) {
        if (until <= 0)
            return ""
        const end = new Date(until)
        const sameDay = end.toDateString() === new Date().toDateString()
        return qsTr("Snoozed until %1").arg(sameDay ? end.toLocaleTimeString(Qt.locale(), Locale.ShortFormat)
                                                    : end.toLocaleDateString(Qt.locale(), Locale.ShortFormat))
    }
    function dueText(days, minutes, language) {
        if (days < 0)
            return qsTr("Overdue")
        const day = days === 0 ? qsTr("Due today") : days === 1 ? qsTr("Due tomorrow") : qsTr("Due in %Ln days", "", days)
        if (minutes < 0)
            return day
        const clock = new Date(2000, 0, 1, Math.floor(minutes / 60), minutes % 60)
        return qsTr("%1 at %2").arg(day).arg(clock.toLocaleTimeString(Qt.locale(), Locale.ShortFormat))
    }

    readonly property color muted: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.62)

    color: Qt.tint(theme.background, Qt.rgba(ink.r, ink.g, ink.b, 0.06))
    border.color: Qt.rgba(ink.r, ink.g, ink.b, 0.32)
    radius: theme.radius
    clip: true

    Connections {
        target: backend
        function onSelectedIdChanged() {
            const row = pane.tasks.indexOf(backend.selectedId)
            if (row >= 0)
                list.positionViewAtIndex(row, ListView.Contain)
        }
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 12
        spacing: 8

        RowLayout {
            Layout.fillWidth: true
            spacing: 8

            Label {
                text: pane.title
                color: pane.ink
                font.pixelSize: 16
                font.bold: true
            }
            Label {
                Layout.fillWidth: true
                text: pane.hint
                color: pane.muted
                font.pixelSize: 12
                elide: Text.ElideRight
            }
            Label {
                objectName: "count"
                text: pane.digits(pane.countsAll ? pane.tasks.count : pane.tasks.activeCount, translator.language)
                color: pane.ink
                font.pixelSize: 13
                font.bold: true
            }
        }

        ListView {
            id: list
            objectName: "list"
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            model: pane.tasks
            spacing: 2
            boundsBehavior: Flickable.StopAtBounds

            delegate: Rectangle {
                id: row
                required property string taskId
                required property string title
                required property string note
                required property bool completed
                required property var tags
                required property bool hasDue
                required property int dueDays
                required property int dueMinutes
                required property string repeat
                required property int subtasksDone
                required property int subtaskCount
                required property double snoozedUntil
                required property int quadrant
                readonly property color ink: pane.inks.length > quadrant ? pane.inks[quadrant] : pane.ink
                required property int blockedBy
                required property int blocking
                required property int timeSpent
                required property double runningSince
                readonly property bool selected: taskId === backend.selectedId

                width: ListView.view.width
                height: content.implicitHeight + 16
                radius: Math.min(4, theme.radius)
                color: selected ? Qt.tint(theme.background, Qt.rgba(theme.foreground.r, theme.foreground.g,
                                                                    theme.foreground.b, 0.12))
                                : "transparent"

                // Which row the keyboard is on, in the quadrant's color.
                Rectangle {
                    anchors.left: parent.left
                    anchors.top: parent.top
                    anchors.bottom: parent.bottom
                    width: 3
                    radius: Math.min(2, theme.radius)
                    color: pane.ink
                    visible: row.selected
                }

                MouseArea {
                    anchors.fill: parent
                    onClicked: backend.selectedId = row.taskId
                    onDoubleClicked: pane.edit(row.taskId)
                }

                RowLayout {
                    id: content
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    anchors.leftMargin: 12
                    anchors.rightMargin: 8
                    spacing: 10

                    // The completion disc: a true circle, so its radius is fixed.
                    Rectangle {
                        Layout.preferredWidth: 18
                        Layout.preferredHeight: 18
                        Layout.alignment: Qt.AlignTop
                        Layout.topMargin: 1
                        radius: 9
                        color: row.completed ? row.ink : "transparent"
                        border.color: row.ink
                        border.width: 2

                        Label {
                            anchors.centerIn: parent
                            visible: row.completed
                            text: "✓"
                            color: theme.background
                            font.pixelSize: 11
                            font.bold: true
                        }
                        MouseArea {
                            anchors.fill: parent
                            anchors.margins: -6
                            onClicked: {
                                backend.selectedId = row.taskId
                                backend.toggleCompleted(row.taskId)
                            }
                        }
                    }

                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 2

                        Label {
                            Layout.fillWidth: true
                            text: row.title
                            wrapMode: Text.Wrap
                            maximumLineCount: 2
                            elide: Text.ElideRight
                            font.pixelSize: 14
                            font.strikeout: row.completed
                            opacity: row.completed ? 0.5 : 1
                        }
                        // When it is due, whether it repeats, how far its
                        // subtasks are, then its tags and the note's first line.
                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 8
                            visible: due.visible || repeats.visible || progress.visible || waits.visible
                                     || holds.visible || timing.visible || tracked.visible || detail.text !== ""
                            opacity: row.completed ? 0.6 : 1

                            Label {
                                id: due
                                objectName: "due"
                                // A finished task is no longer due.
                                visible: row.hasDue && !row.completed
                                text: pane.dueText(row.dueDays, row.dueMinutes, translator.language)
                                color: row.dueDays < 0 ? (theme.colors.red || theme.accent)
                                                       : row.dueDays === 0 ? theme.foreground : pane.muted
                                font.pixelSize: 12
                                font.bold: row.dueDays <= 0
                            }
                            Label {
                                id: repeats
                                objectName: "repeats"
                                visible: row.repeat !== "none"
                                text: pane.repeatNames[row.repeat] || ""
                                color: pane.muted
                                font.pixelSize: 12
                            }
                            // How many tasks it still waits for, and how
                            // many wait for it. A finished task waits for
                            // nothing; what waits for it is free to go.
                            Label {
                                id: waits
                                objectName: "blockedBy"
                                visible: row.blockedBy > 0 && !row.completed
                                text: qsTr("Blocked by %Ln", "", row.blockedBy)
                                color: theme.foreground
                                font.pixelSize: 12
                            }
                            Label {
                                id: holds
                                objectName: "blocking"
                                visible: row.blocking > 0
                                text: qsTr("Blocking %Ln", "", row.blocking)
                                color: pane.muted
                                font.pixelSize: 12
                            }
                            // A timer that runs counts up; one that has
                            // run says what it came to.
                            Label {
                                id: timing
                                objectName: "timer"
                                visible: row.runningSince > 0
                                text: qsTr("Timing %1").arg(pane.elapsed(row.runningSince, pane.clock, pane.precise))
                                color: theme.foreground
                                font.pixelSize: 12
                                font.bold: true
                            }
                            Label {
                                id: tracked
                                objectName: "tracked"
                                visible: row.runningSince === 0 && row.timeSpent > 0
                                text: qsTr("Tracked %1").arg(backend.formatMinutes(row.timeSpent, translator.language))
                                color: pane.muted
                                font.pixelSize: 12
                            }
                            Label {
                                objectName: "snoozed"
                                visible: row.snoozedUntil > 0
                                text: pane.snoozeText(row.snoozedUntil, translator.language)
                                color: pane.muted
                                font.pixelSize: 12
                                font.italic: true
                            }
                            RowLayout {
                                id: progress
                                visible: row.subtaskCount > 0
                                spacing: 5

                                Rectangle {
                                    Layout.preferredWidth: 36
                                    Layout.preferredHeight: 4
                                    radius: Math.min(2, theme.radius)
                                    color: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.16)

                                    Rectangle {
                                        anchors.left: parent.left
                                        anchors.top: parent.top
                                        anchors.bottom: parent.bottom
                                        width: parent.width * row.subtasksDone / Math.max(1, row.subtaskCount)
                                        radius: parent.radius
                                        color: pane.ink
                                    }
                                }
                                Label {
                                    objectName: "progress"
                                    text: pane.digits(row.subtasksDone, translator.language) + "/"
                                          + pane.digits(row.subtaskCount, translator.language)
                                    color: pane.muted
                                    font.pixelSize: 12
                                }
                            }
                            Label {
                                id: detail
                                Layout.fillWidth: true
                                text: [row.tags.map(tag => "#" + tag).join(" "), row.note.split("\n")[0]]
                                          .filter(part => part !== "").join("  ·  ")
                                color: pane.muted
                                font.pixelSize: 12
                                elide: Text.ElideRight
                            }
                        }
                    }
                }
            }
        }
    }

    // An empty quadrant says so, rather than showing a blank pane.
    Label {
        anchors.centerIn: parent
        anchors.verticalCenterOffset: 12
        visible: list.count === 0
        text: pane.emptyText
        color: pane.muted
    }
}
