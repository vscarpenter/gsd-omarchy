import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// One quadrant of the matrix: its name, how many tasks are still to do, and
// the tasks themselves.
Rectangle {
    id: pane

    required property var tasks
    required property string title
    required property string hint
    // The quadrant's own color. It marks the header and the completion disc;
    // everything else stays in the desktop theme's colors.
    required property color ink
    signal edit(string taskId)

    // Takes the language so the digits follow a switch of it.
    function digits(count, language) {
        return count.toLocaleString(Qt.locale(), 'f', 0)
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
                text: pane.digits(pane.tasks.activeCount, translator.language)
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
                        color: row.completed ? pane.ink : "transparent"
                        border.color: pane.ink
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
                        Label {
                            Layout.fillWidth: true
                            visible: text !== ""
                            // Tags first, then the first line of the note.
                            text: [row.tags.map(tag => "#" + tag).join(" "), row.note.split("\n")[0]]
                                      .filter(part => part !== "").join("  ·  ")
                            color: pane.muted
                            font.pixelSize: 12
                            elide: Text.ElideRight
                            opacity: row.completed ? 0.6 : 1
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
        text: qsTr("Nothing here")
        color: pane.muted
    }
}
