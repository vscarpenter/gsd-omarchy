import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// The archive or the trash: what is put away, most recent on top, and the
// two things that can be done with a row. It can be brought back, or it can
// be deleted for good, which the window asks about first.
Rectangle {
    id: shelf

    required property var entries
    required property string title
    required property string hint
    required property string emptyTitle
    required property string emptyBody
    // The four quadrants' colors, for the dot that says where a task belongs.
    required property var inks
    // The trash counts down each row's days; the archive says when.
    property bool countsDown: false
    // Something to do with the whole shelf, such as emptying it.
    property string actionLabel: ""
    signal restore(string taskId)
    signal removeForGood(string taskId, string taskTitle)
    signal action()

    // The row the keyboard is on, as a number, so that it stays where it is
    // when the row under it goes.
    property int row: 0
    readonly property int current: Math.min(row, entries.count - 1)
    function step(delta) {
        row = Math.max(0, Math.min(entries.count - 1, current + delta))
    }
    function restoreCurrent() {
        const id = entries.idAt(current)
        if (id !== "")
            restore(id)
    }
    function removeCurrent() {
        const id = entries.idAt(current)
        if (id !== "")
            removeForGood(id, entries.titleAt(current))
    }
    // Takes the language so the date and digits follow a switch of it.
    function dayText(day, language) {
        // Built from its parts as a local day: parsed as text it would be
        // midnight in UTC, which is the day before anywhere west of there.
        const parts = day.split("-")
        // Kept together as one run, so a right-to-left sentence around it
        // does not reorder its numbers.
        return "\u2068" + new Date(Number(parts[0]), Number(parts[1]) - 1, Number(parts[2])).toLocaleDateString(Qt.locale(), Locale.ShortFormat) + "\u2069"
    }
    function digits(count, language) {
        return count.toLocaleString(Qt.locale(), 'f', 0)
    }
    onCurrentChanged: list.positionViewAtIndex(current, ListView.Contain)

    readonly property color muted: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.62)

    color: Qt.tint(theme.background, Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.04))
    border.color: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.22)
    radius: theme.radius
    clip: true

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 12
        spacing: 8

        RowLayout {
            Layout.fillWidth: true
            // As tall with the button as without, so both shelves line up.
            Layout.minimumHeight: 32
            spacing: 8

            Label {
                text: shelf.title
                font.pixelSize: 16
                font.bold: true
            }
            Label {
                Layout.fillWidth: true
                text: shelf.hint
                color: shelf.muted
                font.pixelSize: 12
                elide: Text.ElideRight
            }
            // For the pointer; the keyboard has the same in the palette.
            Button {
                objectName: "shelfAction"
                visible: shelf.actionLabel !== "" && shelf.entries.count > 0
                text: shelf.actionLabel
                flat: true
                focusPolicy: Qt.NoFocus
                Layout.preferredHeight: 32
                Material.roundedScale: theme.radius
                onClicked: shelf.action()
            }
            Label {
                objectName: "count"
                text: shelf.digits(shelf.entries.count, translator.language)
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
            model: shelf.entries
            spacing: 2
            boundsBehavior: Flickable.StopAtBounds

            delegate: Rectangle {
                id: entry
                required property int index
                required property string taskId
                required property string title
                required property int quadrant
                required property var tags
                required property string day
                required property int daysLeft
                readonly property bool selected: index === shelf.current

                width: ListView.view.width
                height: 44
                radius: Math.min(4, theme.radius)
                color: selected ? Qt.tint(theme.background, Qt.rgba(theme.foreground.r, theme.foreground.g,
                                                                    theme.foreground.b, 0.12))
                                : "transparent"

                MouseArea {
                    anchors.fill: parent
                    onClicked: shelf.row = entry.index
                }

                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 12
                    anchors.rightMargin: 8
                    spacing: 10

                    // The quadrant it came from: a true circle, so its radius is fixed.
                    Rectangle {
                        Layout.preferredWidth: 10
                        Layout.preferredHeight: 10
                        radius: 5
                        color: shelf.inks[entry.quadrant]
                    }
                    Label {
                        Layout.fillWidth: true
                        text: entry.title
                        elide: Text.ElideRight
                        font.pixelSize: 14
                    }
                    Label {
                        visible: text !== "" && !entry.selected
                        text: entry.tags.map(tag => "#" + tag).join(" ")
                        color: shelf.muted
                        font.pixelSize: 12
                        elide: Text.ElideRight
                        Layout.maximumWidth: 180
                    }
                    // The same two things the keyboard does, for the pointer.
                    Button {
                        visible: entry.selected
                        text: qsTr("Restore")
                        flat: true
                        focusPolicy: Qt.NoFocus
                        Layout.preferredHeight: 32
                        Material.roundedScale: theme.radius
                        onClicked: shelf.restore(entry.taskId)
                    }
                    Button {
                        visible: entry.selected
                        text: qsTr("Delete permanently")
                        flat: true
                        focusPolicy: Qt.NoFocus
                        Layout.preferredHeight: 32
                        Material.roundedScale: theme.radius
                        onClicked: shelf.removeForGood(entry.taskId, entry.title)
                    }
                    Label {
                        objectName: "when"
                        text: !shelf.countsDown ? qsTr("Archived %1").arg(shelf.dayText(entry.day, translator.language))
                                                : entry.daysLeft <= 0 ? qsTr("Last day")
                                                                      : qsTr("%Ln days left", "", entry.daysLeft)
                        color: shelf.countsDown && entry.daysLeft <= 0 ? (theme.colors.red || theme.accent) : shelf.muted
                        font.pixelSize: 12
                    }
                }
            }
        }

        Label {
            Layout.fillWidth: true
            visible: shelf.entries.count > 0
            text: qsTr("R restores the task, Delete removes it for good, and Esc goes back to the matrix.")
            color: shelf.muted
            font.pixelSize: 12
            wrapMode: Text.Wrap
        }
    }

    // An empty shelf says what would be on it, rather than showing a blank pane.
    ColumnLayout {
        anchors.centerIn: parent
        width: Math.min(parent.width - 48, 420)
        visible: shelf.entries.count === 0
        spacing: 6

        Label {
            objectName: "empty"
            Layout.fillWidth: true
            text: shelf.emptyTitle
            font.bold: true
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.Wrap
        }
        Label {
            Layout.fillWidth: true
            text: shelf.emptyBody
            color: shelf.muted
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.Wrap
        }
    }
}
