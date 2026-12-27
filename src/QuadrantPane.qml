import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// One quadrant of the matrix (or a smart view's task list): its name, how many
// tasks are still to do, optional "+" quick-composer trigger, drag-and-drop
// target highlight, and task rows with inline actions and overflow/context menu.
Rectangle {
    id: pane

    required property var tasks
    // 0..3 in the matrix grid; -1 for a smart view's mixed list.
    property int quadrantIndex: -1
    property bool dropTarget: false
    // The time by the app's clock, for a timer that runs, and whether
    // to count its seconds: the window keeps both.
    property double clock: 0
    property bool precise: true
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
    property var quadrantNames: [qsTr("Do First"), qsTr("Schedule"), qsTr("Delegate"), qsTr("Eliminate")]
    property string emptyText: qsTr("Nothing here")
    property bool countsAll: false

    signal edit(string taskId)
    signal inspect(string taskId)
    signal addTask(int quadrant)
    signal openMenu(var info, Item anchorItem, real localX, real localY)
    signal dragMoved(string taskId, string taskTitle, Item sourceItem, real localX, real localY)
    signal dragFinished(string taskId, Item sourceItem, real localX, real localY)

    function digits(count, language) {
        return count.toLocaleString(Qt.locale(), 'f', 0)
    }

    readonly property var repeatNames: ({ daily: qsTr("Daily"), weekly: qsTr("Weekly"), monthly: qsTr("Monthly") })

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

    color: dropTarget ? Qt.tint(theme.background, Qt.rgba(ink.r, ink.g, ink.b, 0.14))
                      : Qt.tint(theme.background, Qt.rgba(ink.r, ink.g, ink.b, 0.06))
    border.width: dropTarget ? 2 : 1
    border.color: dropTarget ? ink : Qt.rgba(ink.r, ink.g, ink.b, 0.32)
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

    component ActionPill: Rectangle {
        id: pill
        property string label: ""
        property string tip: ""
        property bool destructive: false
        signal triggered()

        implicitWidth: Math.max(24, pillLabel.implicitWidth + 10)
        implicitHeight: 22
        radius: Math.min(4, theme.radius)
        color: pillMouse.containsMouse
                   ? Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.12)
                   : "transparent"

        Label {
            id: pillLabel
            anchors.centerIn: parent
            text: pill.label
            font.pixelSize: 11
            font.bold: pill.label === "⋯"
            color: pill.destructive ? (theme.colors.red || theme.accent)
                 : pillMouse.containsMouse ? theme.foreground : pane.muted
        }
        MouseArea {
            id: pillMouse
            anchors.fill: parent
            hoverEnabled: true
            cursorShape: Qt.PointingHandCursor
            onClicked: pill.triggered()
        }
        ToolTip.visible: pillMouse.containsMouse && pill.tip !== ""
        ToolTip.delay: 400
        ToolTip.text: pill.tip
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
            Rectangle {
                id: addBtn
                objectName: "addInQuadrant"
                visible: pane.quadrantIndex >= 0
                Layout.preferredWidth: 22
                Layout.preferredHeight: 22
                radius: Math.min(4, theme.radius)
                color: addMouse.containsMouse
                           ? Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.12)
                           : "transparent"

                Label {
                    anchors.centerIn: parent
                    text: "+"
                    font.pixelSize: 15
                    font.bold: true
                    color: addMouse.containsMouse ? pane.ink : pane.muted
                }
                MouseArea {
                    id: addMouse
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: pane.addTask(pane.quadrantIndex)
                }
                ToolTip.visible: addMouse.containsMouse
                ToolTip.delay: 400
                ToolTip.text: qsTr("Add to %1").arg(pane.title)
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
                required property bool escalating
                required property int escalationTarget
                required property int todayRank
                readonly property bool selected: taskId === backend.selectedId
                readonly property bool activeRow: selected || rowHover.hovered

                function menuPayload() {
                    return {
                        id: row.taskId,
                        title: row.title,
                        completed: row.completed,
                        quadrant: row.quadrant,
                        urgent: row.quadrant === 0 || row.quadrant === 2,
                        runningTimer: row.runningSince > 0
                    }
                }

                width: ListView.view.width
                height: content.implicitHeight + 16
                radius: Math.min(4, theme.radius)
                color: selected ? Qt.tint(theme.background, Qt.rgba(theme.foreground.r, theme.foreground.g,
                                                                    theme.foreground.b, 0.12))
                     : rowHover.hovered ? Qt.tint(theme.background, Qt.rgba(theme.foreground.r, theme.foreground.g,
                                                                            theme.foreground.b, 0.05))
                     : "transparent"

                HoverHandler { id: rowHover }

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
                    id: rowClick
                    anchors.fill: parent
                    acceptedButtons: Qt.LeftButton | Qt.RightButton
                    onClicked: mouse => {
                        backend.selectedId = row.taskId
                        if (mouse.button === Qt.RightButton)
                            pane.openMenu(row.menuPayload(), row, mouse.x, mouse.y)
                    }
                    onDoubleClicked: mouse => {
                        if (mouse.button === Qt.LeftButton)
                            pane.edit(row.taskId)
                    }
                }

                RowLayout {
                    id: content
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    anchors.leftMargin: pane.quadrantIndex >= 0 ? 6 : 12
                    anchors.rightMargin: 8
                    spacing: 8

                    // Drag grip in the 2x2 matrix for moving a task between quadrants.
                    Item {
                        id: dragGrip
                        objectName: "dragGrip"
                        visible: pane.quadrantIndex >= 0
                        Layout.preferredWidth: 12
                        Layout.preferredHeight: 20
                        Layout.alignment: Qt.AlignTop
                        opacity: row.activeRow ? 0.75 : 0

                        Label {
                            anchors.centerIn: parent
                            text: "⋮⋮"
                            font.pixelSize: 11
                            color: pane.muted
                        }
                        MouseArea {
                            id: dragArea
                            anchors.fill: parent
                            anchors.margins: -3
                            preventStealing: true
                            cursorShape: pressed ? Qt.ClosedHandCursor : Qt.OpenHandCursor
                            property bool dragging: false
                            property point startPt: Qt.point(0, 0)
                            onPressed: mouse => {
                                backend.selectedId = row.taskId
                                startPt = Qt.point(mouse.x, mouse.y)
                                dragging = false
                            }
                            onPositionChanged: mouse => {
                                if (!pressed)
                                    return
                                if (!dragging && (Math.abs(mouse.x - startPt.x) > 4 || Math.abs(mouse.y - startPt.y) > 4))
                                    dragging = true
                                if (dragging)
                                    pane.dragMoved(row.taskId, row.title, dragGrip, mouse.x, mouse.y)
                            }
                            onReleased: mouse => {
                                if (dragging) {
                                    dragging = false
                                    pane.dragFinished(row.taskId, dragGrip, mouse.x, mouse.y)
                                }
                            }
                            onCanceled: {
                                if (dragging) {
                                    dragging = false
                                    pane.dragFinished("", dragGrip, 0, 0)
                                }
                            }
                        }
                    }

                    // The completion disc: a true circle, so its radius is fixed.
                    Rectangle {
                        Layout.preferredWidth: 18
                        Layout.preferredHeight: 18
                        Layout.alignment: Qt.AlignTop
                        Layout.topMargin: 2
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
                            cursorShape: Qt.PointingHandCursor
                            onClicked: {
                                backend.selectedId = row.taskId
                                backend.toggleCompleted(row.taskId)
                            }
                        }
                    }

                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 2

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 4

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

                            // Task-level quick actions revealed on hover or selection,
                            // matching the web app's desktop task card actions + overflow menu.
                            RowLayout {
                                id: inlineActions
                                objectName: "rowActions"
                                visible: row.activeRow
                                Layout.alignment: Qt.AlignTop
                                spacing: 2

                                ActionPill {
                                    objectName: "rowInspectBtn"
                                    label: qsTr("Details")
                                    tip: qsTr("View details")
                                    onTriggered: {
                                        backend.selectedId = row.taskId
                                        pane.inspect(row.taskId)
                                    }
                                }
                                ActionPill {
                                    objectName: "rowSaveBtn"
                                    label: row.completed ? qsTr("Archive") : qsTr("Save")
                                    tip: row.completed ? qsTr("Archive the completed task") : qsTr("Move to Saved")
                                    onTriggered: {
                                        backend.selectedId = row.taskId
                                        if (row.completed)
                                            backend.archive(row.taskId)
                                        else
                                            backend.moveToSaved(row.taskId)
                                    }
                                }
                                ActionPill {
                                    objectName: "rowEditBtn"
                                    label: qsTr("Edit")
                                    tip: qsTr("Edit task")
                                    onTriggered: {
                                        backend.selectedId = row.taskId
                                        pane.edit(row.taskId)
                                    }
                                }
                                ActionPill {
                                    objectName: "rowDeleteBtn"
                                    label: qsTr("Delete")
                                    tip: qsTr("Delete the task")
                                    destructive: true
                                    onTriggered: {
                                        backend.selectedId = row.taskId
                                        backend.remove(row.taskId)
                                    }
                                }
                                ActionPill {
                                    id: moreBtn
                                    objectName: "rowMoreBtn"
                                    label: "⋯"
                                    tip: qsTr("More actions")
                                    onTriggered: {
                                        backend.selectedId = row.taskId
                                        pane.openMenu(row.menuPayload(), moreBtn, 0, moreBtn.height + 2)
                                    }
                                }
                            }
                        }

                        // Metadata chips row
                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 8
                            visible: todayBadge.visible || due.visible || escalatingBadge.visible || repeats.visible
                                     || progress.visible || waits.visible || holds.visible || timing.visible
                                     || tracked.visible || detail.text !== ""
                            opacity: row.completed ? 0.6 : 1

                            Label {
                                id: todayBadge
                                objectName: "todayBadge"
                                visible: row.todayRank > 0 && !row.completed
                                text: qsTr("Today #%1").arg(pane.digits(row.todayRank, translator.language))
                                color: theme.accent
                                font.pixelSize: 12
                                font.bold: true
                            }
                            Label {
                                id: due
                                objectName: "due"
                                visible: row.hasDue && !row.completed
                                text: pane.dueText(row.dueDays, row.dueMinutes, translator.language)
                                color: row.dueDays < 0 ? (theme.colors.red || theme.accent)
                                                       : row.dueDays === 0 ? theme.foreground : pane.muted
                                font.pixelSize: 12
                                font.bold: row.dueDays <= 0
                            }
                            Label {
                                id: escalatingBadge
                                objectName: "escalating"
                                visible: row.escalating && !row.completed && row.escalationTarget >= 0
                                text: qsTr("Escalating · Mark urgent")
                                color: row.escalationTarget >= 0 && pane.inks.length > row.escalationTarget
                                           ? pane.inks[row.escalationTarget]
                                           : (theme.colors.yellow || theme.accent)
                                font.pixelSize: 12
                                font.bold: true
                                MouseArea {
                                    anchors.fill: parent
                                    anchors.margins: -3
                                    cursorShape: Qt.PointingHandCursor
                                    onClicked: backend.markUrgent(row.taskId)
                                }
                            }
                            Label {
                                id: repeats
                                objectName: "repeats"
                                visible: row.repeat !== "none"
                                text: pane.repeatNames[row.repeat] || ""
                                color: pane.muted
                                font.pixelSize: 12
                            }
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
                            Label {
                                id: timing
                                objectName: "timer"
                                visible: row.runningSince > 0
                                text: qsTr("Timing %1").arg(pane.elapsed(row.runningSince, pane.clock, pane.precise))
                                color: theme.foreground
                                font.pixelSize: 12
                                font.bold: true
                                MouseArea {
                                    anchors.fill: parent
                                    anchors.margins: -3
                                    cursorShape: Qt.PointingHandCursor
                                    onClicked: backend.toggleTimer(row.taskId)
                                }
                            }
                            Label {
                                id: tracked
                                objectName: "tracked"
                                visible: row.runningSince === 0 && row.timeSpent > 0
                                text: qsTr("Tracked %1").arg(backend.formatMinutes(row.timeSpent, translator.language))
                                color: pane.muted
                                font.pixelSize: 12
                                MouseArea {
                                    anchors.fill: parent
                                    anchors.margins: -3
                                    cursorShape: Qt.PointingHandCursor
                                    onClicked: backend.toggleTimer(row.taskId)
                                }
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

    Label {
        anchors.centerIn: parent
        anchors.verticalCenterOffset: 12
        visible: list.count === 0
        text: pane.emptyText
        color: pane.muted
    }
}
