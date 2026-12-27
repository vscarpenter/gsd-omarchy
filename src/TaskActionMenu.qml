import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// Per-task overflow and right-click context menu matching the web card menu:
// inspect, edit, mark urgent, today pick, timer, save/archive, move quadrant,
// snooze, share, duplicate, and delete.
Popup {
    id: menu
    objectName: "taskActionMenu"
    width: 260
    modal: true
    focus: true
    padding: 6
    background: Rectangle {
        color: theme.background
        border.color: theme.colors.selection
        radius: theme.radius
    }

    required property bool rightToLeft
    required property var quadrantNames
    required property var quadrantInks

    signal viewDetails(string taskId)
    signal editTask(string taskId)
    signal snoozeTask(string taskId)
    signal shareTask(string taskId)
    signal returnFocus()

    property string taskId: ""
    property bool completed: false
    property int quadrant: 0
    property bool urgent: false
    property bool pickedForToday: false
    property bool todayHasFreeSlot: true
    property bool runningTimer: false
    property var afterClose: null

    readonly property color muted: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.62)

    function openForTask(info, anchorItem, localX, localY) {
        taskId = info.id
        completed = Boolean(info.completed)
        quadrant = info.quadrant || 0
        urgent = Boolean(info.urgent)
        pickedForToday = backend.isPickedForToday(taskId)
        todayHasFreeSlot = backend.todayHasFreeSlot
        runningTimer = Boolean(info.runningTimer)
        rebuild()

        if (anchorItem && parent) {
            const pt = anchorItem.mapToItem(parent, localX || 0, localY || 0)
            const maxX = Math.max(12, parent.width - width - 12)
            const estH = Math.min(itemsModel.count * 30 + 12, parent.height - 24)
            const maxY = Math.max(12, parent.height - estH - 12)
            x = Math.max(12, Math.min(maxX, Math.round(pt.x)))
            y = Math.max(12, Math.min(maxY, Math.round(pt.y)))
        }
        afterClose = null
        open()
    }

    function rebuild() {
        itemsModel.clear()
        itemsModel.append({ actionKey: "details", label: qsTr("View details"), hint: "I", itemEnabled: true, destructive: false, dotQuadrant: -1 })
        itemsModel.append({ actionKey: "edit", label: qsTr("Edit task"), hint: "E", itemEnabled: true, destructive: false, dotQuadrant: -1 })

        if (!completed && !urgent) {
            const target = quadrant === 1 ? 0 : 2
            itemsModel.append({ actionKey: "urgent", label: qsTr("Mark urgent"),
                                hint: quadrantNames[target], itemEnabled: true, destructive: false, dotQuadrant: target })
        }
        if (!completed) {
            if (pickedForToday) {
                itemsModel.append({ actionKey: "removeToday", label: qsTr("Remove from today"), hint: "F", itemEnabled: true, destructive: false, dotQuadrant: -1 })
            } else if (todayHasFreeSlot) {
                itemsModel.append({ actionKey: "addToday", label: qsTr("Add to today"), hint: "F", itemEnabled: true, destructive: false, dotQuadrant: -1 })
            } else {
                itemsModel.append({ actionKey: "todayFull", label: qsTr("Today is full"), hint: "", itemEnabled: false, destructive: false, dotQuadrant: -1 })
            }
        }
        if (!completed || runningTimer) {
            itemsModel.append({ actionKey: "timer", label: runningTimer ? qsTr("Stop timer") : qsTr("Start timer"),
                                hint: "S", itemEnabled: true, destructive: false, dotQuadrant: -1 })
        }
        if (!completed) {
            itemsModel.append({ actionKey: "save", label: qsTr("Move to Saved"), hint: "B", itemEnabled: true, destructive: false, dotQuadrant: -1 })
            for (let q = 0; q < 4; ++q) {
                if (q !== quadrant) {
                    itemsModel.append({ actionKey: "move-" + q,
                                        label: qsTr("Move to %1").arg(quadrantNames[q]),
                                        hint: String(q + 1), itemEnabled: true, destructive: false, dotQuadrant: q })
                }
            }
            itemsModel.append({ actionKey: "snooze", label: qsTr("Snooze…"), hint: "Z", itemEnabled: true, destructive: false, dotQuadrant: -1 })
        } else {
            itemsModel.append({ actionKey: "archive", label: qsTr("Archive"), hint: "A", itemEnabled: true, destructive: false, dotQuadrant: -1 })
        }
        itemsModel.append({ actionKey: "share", label: qsTr("Share…"), hint: "", itemEnabled: true, destructive: false, dotQuadrant: -1 })
        itemsModel.append({ actionKey: "duplicate", label: qsTr("Duplicate"), hint: "Ctrl+D", itemEnabled: true, destructive: false, dotQuadrant: -1 })
        itemsModel.append({ actionKey: "delete", label: qsTr("Delete"), hint: "D", itemEnabled: true, destructive: true, dotQuadrant: -1 })
        actionList.currentIndex = 0
    }

    function trigger(row) {
        if (row < 0 || row >= itemsModel.count)
            return
        const entry = itemsModel.get(row)
        if (!entry.itemEnabled)
            return
        const id = taskId
        const key = entry.actionKey
        afterClose = () => {
            backend.selectedId = id
            if (key === "details")
                menu.viewDetails(id)
            else if (key === "edit")
                menu.editTask(id)
            else if (key === "urgent")
                backend.markUrgent(id)
            else if (key === "addToday")
                backend.addToToday(id)
            else if (key === "removeToday")
                backend.removeFromToday(id)
            else if (key === "timer")
                backend.toggleTimer(id)
            else if (key === "save")
                backend.moveToSaved(id)
            else if (key === "archive")
                backend.archive(id)
            else if (key.startsWith("move-"))
                backend.moveToQuadrant(id, parseInt(key.slice(5)))
            else if (key === "snooze")
                menu.snoozeTask(id)
            else if (key === "share")
                menu.shareTask(id)
            else if (key === "duplicate")
                backend.duplicateTask(id)
            else if (key === "delete")
                backend.remove(id)
        }
        close()
    }

    onOpened: actionList.forceActiveFocus()
    onClosed: {
        returnFocus()
        const then = afterClose
        afterClose = null
        if (then)
            then()
    }

    ListModel { id: itemsModel }

    contentItem: ListView {
        id: actionList
        objectName: "taskActionList"
        implicitHeight: Math.min(itemsModel.count * 30, menu.parent ? menu.parent.height - 36 : 450)
        model: itemsModel
        clip: true
        focus: true
        boundsBehavior: Flickable.StopAtBounds
        keyNavigationEnabled: true
        LayoutMirroring.enabled: menu.rightToLeft
        LayoutMirroring.childrenInherit: true
        Keys.onReturnPressed: menu.trigger(currentIndex)
        Keys.onEnterPressed: menu.trigger(currentIndex)
        Keys.onSpacePressed: menu.trigger(currentIndex)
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
            id: itemRow
            required property int index
            required property string actionKey
            required property string label
            required property string hint
            required property bool itemEnabled
            required property bool destructive
            required property int dotQuadrant

            objectName: "taskMenu-" + actionKey
            width: ListView.view.width
            height: 30
            radius: Math.min(4, theme.radius)
            opacity: itemEnabled ? 1 : 0.45
            color: ListView.isCurrentItem && itemEnabled
                       ? Qt.tint(theme.background, Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.12))
                       : rowMouse.containsMouse && itemEnabled
                             ? Qt.tint(theme.background, Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.07))
                             : "transparent"

            MouseArea {
                id: rowMouse
                anchors.fill: parent
                hoverEnabled: true
                enabled: itemRow.itemEnabled
                onEntered: actionList.currentIndex = itemRow.index
                onClicked: menu.trigger(itemRow.index)
            }

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 10
                anchors.rightMargin: 10
                spacing: 8

                Rectangle {
                    visible: itemRow.dotQuadrant >= 0
                    Layout.preferredWidth: 8
                    Layout.preferredHeight: 8
                    radius: 4
                    color: itemRow.dotQuadrant >= 0 ? menu.quadrantInks[itemRow.dotQuadrant] : "transparent"
                }
                Label {
                    Layout.fillWidth: true
                    text: itemRow.label
                    color: itemRow.destructive ? (theme.colors.red || theme.accent) : theme.foreground
                    font.pixelSize: 13
                    elide: Text.ElideRight
                }
                Label {
                    visible: itemRow.hint !== ""
                    text: itemRow.hint
                    color: menu.muted
                    font.pixelSize: 11
                }
            }
        }
    }
}
