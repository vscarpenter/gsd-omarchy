import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// Today's top three strip above the matrix: shows up to three picks for today,
// offers carry-over and suggestions without picking automatically, and hosts
// the quiet weekly-sweep entry cue when a sweep is due.
Rectangle {
    id: strip
    objectName: "todayStrip"

    required property var inks
    required property var quadrantNames
    property bool expanded: false

    signal openTask(string taskId)
    signal openSweep()

    readonly property var picks: backend.todayPicks
    readonly property var carryOver: backend.todayCarryOver
    readonly property var suggestions: backend.todaySuggestions
    readonly property color muted: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.62)

    visible: backend.taskCount > 0
             && (picks.length > 0 || backend.todayNeedsTidy || backend.todayHasFreeSlot || backend.sweepEntryShown)
    implicitHeight: stripRows.implicitHeight + 16
    color: Qt.tint(theme.background, Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.04))
    border.color: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.2)
    radius: theme.radius

    ColumnLayout {
        id: stripRows
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.margins: 8
        anchors.leftMargin: 12
        anchors.rightMargin: 12
        spacing: 6

        RowLayout {
            Layout.fillWidth: true
            spacing: 10

            Label {
                text: qsTr("Today")
                font.pixelSize: 14
                font.bold: true
            }
            Label {
                visible: strip.picks.length > 0
                text: strip.picks.length.toLocaleString(Qt.locale(), 'f', 0) + "/3"
                color: strip.muted
                font.pixelSize: 12
            }
            Button {
                id: todayPickToggle
                objectName: "todayPickToggle"
                visible: backend.todayHasFreeSlot
                text: qsTr("Pick up to three for today")
                flat: true
                topInset: 0
                bottomInset: 0
                implicitHeight: 28
                leftPadding: 8
                rightPadding: 8
                focusPolicy: Qt.NoFocus
                Material.roundedScale: theme.radius
                contentItem: Label {
                    text: todayPickToggle.text
                    color: theme.accent
                    font.pixelSize: 12
                    font.bold: true
                    verticalAlignment: Text.AlignVCenter
                }
                onClicked: strip.expanded = !strip.expanded
            }
            Item { Layout.fillWidth: true }
            Button {
                objectName: "sweepEntryButton"
                visible: backend.sweepEntryShown
                text: qsTr("Weekly sweep · %Ln tasks", "", backend.sweepCandidateCount)
                flat: true
                topInset: 0
                bottomInset: 0
                implicitHeight: 28
                leftPadding: 8
                rightPadding: 8
                focusPolicy: Qt.NoFocus
                Material.roundedScale: theme.radius
                onClicked: strip.openSweep()
            }
        }

        // Picked tasks for today (up to 3).
        Repeater {
            model: strip.picks
            delegate: Rectangle {
                id: pickRow
                required property int index
                required property var modelData
                objectName: "todayPick-" + index
                Layout.fillWidth: true
                implicitHeight: 32
                radius: Math.min(4, theme.radius)
                color: modelData.id === backend.selectedId
                           ? Qt.tint(theme.background, Qt.rgba(theme.foreground.r, theme.foreground.g,
                                                               theme.foreground.b, 0.12))
                           : Qt.tint(theme.background, Qt.rgba(theme.foreground.r, theme.foreground.g,
                                                               theme.foreground.b, 0.03))

                MouseArea {
                    anchors.fill: parent
                    onClicked: backend.selectedId = pickRow.modelData.id
                    onDoubleClicked: strip.openTask(pickRow.modelData.id)
                }

                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 8
                    anchors.rightMargin: 6
                    spacing: 8

                    Rectangle {
                        Layout.preferredWidth: 8
                        Layout.preferredHeight: 8
                        radius: 4
                        color: strip.inks[pickRow.modelData.quadrant]
                    }
                    Label {
                        Layout.fillWidth: true
                        text: pickRow.modelData.title
                        font.pixelSize: 13
                        elide: Text.ElideRight
                    }
                    ToolButton {
                        visible: !backend.todayNeedsTidy && strip.picks.length > 1
                        enabled: pickRow.index > 0
                        text: "↑"
                        focusPolicy: Qt.NoFocus
                        Layout.preferredWidth: 26
                        Layout.preferredHeight: 26
                        Accessible.name: qsTr("Move up")
                        onClicked: backend.moveTodayPick(pickRow.modelData.id, -1)
                    }
                    ToolButton {
                        visible: !backend.todayNeedsTidy && strip.picks.length > 1
                        enabled: pickRow.index < strip.picks.length - 1
                        text: "↓"
                        focusPolicy: Qt.NoFocus
                        Layout.preferredWidth: 26
                        Layout.preferredHeight: 26
                        Accessible.name: qsTr("Move down")
                        onClicked: backend.moveTodayPick(pickRow.modelData.id, 1)
                    }
                    ToolButton {
                        text: "✓"
                        focusPolicy: Qt.NoFocus
                        Layout.preferredWidth: 26
                        Layout.preferredHeight: 26
                        Accessible.name: qsTr("Complete")
                        onClicked: backend.toggleCompleted(pickRow.modelData.id)
                    }
                    ToolButton {
                        objectName: "todayRemove-" + pickRow.index
                        text: "×"
                        focusPolicy: Qt.NoFocus
                        Layout.preferredWidth: 26
                        Layout.preferredHeight: 26
                        Accessible.name: qsTr("Remove from today")
                        onClicked: backend.removeFromToday(pickRow.modelData.id)
                    }
                }
            }
        }

        // Two-device conflict tidy offer.
        RowLayout {
            objectName: "todayTidyRow"
            Layout.fillWidth: true
            visible: backend.todayNeedsTidy
            spacing: 10

            Label {
                Layout.fillWidth: true
                text: qsTr("Two devices picked for today. Tidy up?")
                font.pixelSize: 12
                wrapMode: Text.Wrap
            }
            Chip {
                objectName: "todayTidyAccept"
                text: qsTr("Tidy")
                on: true
                onClicked: backend.tidyToday()
            }
            Button {
                objectName: "todayTidyDismiss"
                text: qsTr("Not now")
                flat: true
                topInset: 0
                bottomInset: 0
                implicitHeight: 28
                focusPolicy: Qt.NoFocus
                Material.roundedScale: theme.radius
                onClicked: backend.dismissTodayTidy()
            }
        }

        // Carry-over and suggestions panel.
        ColumnLayout {
            objectName: "todaySuggestionsPanel"
            Layout.fillWidth: true
            visible: backend.todayHasFreeSlot && strip.expanded
            spacing: 4

            Label {
                objectName: "todayCarryOverLabel"
                visible: strip.carryOver.fromDate !== undefined
                text: backend.todayCarryOverLabel(translator.language)
                color: strip.muted
                font.pixelSize: 12
                font.bold: true
            }
            Repeater {
                model: strip.carryOver.tasks || []
                delegate: RowLayout {
                    required property int index
                    required property var modelData
                    Layout.fillWidth: true
                    spacing: 8

                    Rectangle {
                        Layout.preferredWidth: 8
                        Layout.preferredHeight: 8
                        radius: 4
                        color: strip.inks[modelData.quadrant]
                    }
                    Label {
                        Layout.fillWidth: true
                        text: modelData.title
                        font.pixelSize: 13
                        elide: Text.ElideRight
                    }
                    Chip {
                        objectName: "todayCarryAdd-" + index
                        text: qsTr("Add to today")
                        on: false
                        onClicked: backend.addToToday(modelData.id)
                    }
                }
            }

            Repeater {
                model: strip.suggestions
                delegate: RowLayout {
                    required property int index
                    required property var modelData
                    Layout.fillWidth: true
                    spacing: 8

                    Rectangle {
                        Layout.preferredWidth: 8
                        Layout.preferredHeight: 8
                        radius: 4
                        color: strip.inks[modelData.quadrant]
                    }
                    Label {
                        Layout.fillWidth: true
                        text: modelData.title
                        font.pixelSize: 13
                        elide: Text.ElideRight
                    }
                    Chip {
                        objectName: "todaySuggestAdd-" + index
                        text: qsTr("Add to today")
                        on: false
                        onClicked: backend.addToToday(modelData.id)
                    }
                }
            }

            Label {
                objectName: "todaySuggestionsEmpty"
                visible: (strip.carryOver.tasks === undefined || strip.carryOver.tasks.length === 0)
                         && strip.suggestions.length === 0
                text: qsTr("Nothing to suggest right now.")
                color: strip.muted
                font.pixelSize: 12
            }
        }
    }
}
