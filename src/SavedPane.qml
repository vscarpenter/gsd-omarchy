import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// Saved items: reading, ideas, and reference kept outside the four quadrants.
// Newest saved first, searchable by title, note, or tag, with short-note
// editing, URL opening, Return to matrix, and deletion to Trash.
Rectangle {
    id: pane

    required property var entries
    required property var inks

    signal editNotes(string taskId, string title, string note)
    signal returnToMatrix(string taskId, string title, int quadrant, string dueDate, string dueTime)
    signal shareSaved(string taskId)
    signal deleteSaved(string taskId)

    property int row: 0
    readonly property int current: Math.max(0, Math.min(row, Math.max(0, entries.count - 1)))
    readonly property bool searching: searchField.activeFocus
    readonly property color muted: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.62)

    function step(delta) {
        if (entries.count > 0)
            row = Math.max(0, Math.min(entries.count - 1, current + delta))
    }
    function selectTask(id) {
        searchField.text = ""
        entries.filter = ""
        const idx = entries.indexOf(id)
        if (idx >= 0)
            row = idx
    }
    function focusSearch() {
        searchField.forceActiveFocus()
    }
    function editCurrentNotes() {
        const id = entries.idAt(current)
        if (id !== "")
            editNotes(id, entries.titleAt(current), entries.noteAt(current))
    }
    function returnCurrent() {
        const id = entries.idAt(current)
        if (id !== "")
            returnToMatrix(id, entries.titleAt(current), entries.quadrantAt(current),
                           entries.dueDateAt(current), entries.dueTimeAt(current))
    }
    function deleteCurrent() {
        const id = entries.idAt(current)
        if (id !== "")
            deleteSaved(id)
    }
    function dayText(day, language) {
        const parts = day.split("-")
        return "\u2068" + new Date(Number(parts[0]), Number(parts[1]) - 1, Number(parts[2]))
                              .toLocaleDateString(Qt.locale(), Locale.ShortFormat) + "\u2069"
    }
    function digits(count, language) {
        return count.toLocaleString(Qt.locale(), 'f', 0)
    }
    onCurrentChanged: list.positionViewAtIndex(current, ListView.Contain)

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
            Layout.minimumHeight: 36
            spacing: 10

            Label {
                text: qsTr("Saved")
                font.pixelSize: 16
                font.bold: true
            }
            Label {
                Layout.fillWidth: true
                text: qsTr("Reading, ideas, and reference for later")
                color: pane.muted
                font.pixelSize: 12
                elide: Text.ElideRight
            }
            TextField {
                id: searchField
                objectName: "savedSearch"
                visible: pane.entries.totalCount > 0 || text !== ""
                Layout.preferredWidth: 220
                placeholderText: qsTr("Search Saved")
                Material.roundedScale: theme.radius
                onTextChanged: {
                    pane.entries.filter = text
                    pane.row = 0
                }
                Keys.onEscapePressed: event => {
                    if (text !== "") {
                        text = ""
                        pane.entries.filter = ""
                    }
                    pane.forceActiveFocus()
                    event.accepted = true
                }
                Keys.onDownPressed: pane.forceActiveFocus()
            }
            Label {
                objectName: "count"
                text: pane.digits(pane.entries.count, translator.language)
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
            model: pane.entries
            spacing: 4
            boundsBehavior: Flickable.StopAtBounds

            delegate: Rectangle {
                id: entry
                required property int index
                required property string taskId
                required property string title
                required property string note
                required property var links
                required property int quadrant
                required property var tags
                required property string day
                required property string dueDate
                required property string dueTime
                readonly property bool selected: index === pane.current

                width: ListView.view.width
                height: rowBody.implicitHeight + 16
                radius: Math.min(4, theme.radius)
                color: selected ? Qt.tint(theme.background, Qt.rgba(theme.foreground.r, theme.foreground.g,
                                                                    theme.foreground.b, 0.12))
                                : "transparent"

                MouseArea {
                    anchors.fill: parent
                    onClicked: pane.row = entry.index
                    onDoubleClicked: pane.editNotes(entry.taskId, entry.title, entry.note)
                }

                ColumnLayout {
                    id: rowBody
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    anchors.leftMargin: 12
                    anchors.rightMargin: 8
                    spacing: 4

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 10

                        Rectangle {
                            Layout.preferredWidth: 10
                            Layout.preferredHeight: 10
                            radius: 5
                            color: pane.inks[entry.quadrant]
                        }
                        Label {
                            Layout.fillWidth: true
                            text: entry.title
                            elide: Text.ElideRight
                            font.pixelSize: 14
                            font.bold: true
                        }
                        Button {
                            objectName: "savedNotesBtn"
                            visible: entry.selected
                            text: qsTr("Edit notes")
                            flat: true
                            topInset: 0
                            bottomInset: 0
                            implicitHeight: 30
                            focusPolicy: Qt.NoFocus
                            Material.roundedScale: theme.radius
                            onClicked: pane.editNotes(entry.taskId, entry.title, entry.note)
                        }
                        Button {
                            objectName: "savedReturnBtn"
                            visible: entry.selected
                            text: qsTr("Return to matrix")
                            flat: true
                            topInset: 0
                            bottomInset: 0
                            implicitHeight: 30
                            focusPolicy: Qt.NoFocus
                            Material.roundedScale: theme.radius
                            onClicked: pane.returnToMatrix(entry.taskId, entry.title, entry.quadrant,
                                                           entry.dueDate, entry.dueTime)
                        }
                        Button {
                            objectName: "savedShareBtn"
                            visible: entry.selected
                            text: qsTr("Share…")
                            flat: true
                            topInset: 0
                            bottomInset: 0
                            implicitHeight: 30
                            focusPolicy: Qt.NoFocus
                            Material.roundedScale: theme.radius
                            onClicked: pane.shareSaved(entry.taskId)
                        }
                        Button {
                            objectName: "savedDeleteBtn"
                            visible: entry.selected
                            text: qsTr("Delete")
                            flat: true
                            topInset: 0
                            bottomInset: 0
                            implicitHeight: 30
                            focusPolicy: Qt.NoFocus
                            Material.foreground: theme.colors.red || theme.accent
                            Material.roundedScale: theme.radius
                            onClicked: pane.deleteSaved(entry.taskId)
                        }
                        Label {
                            objectName: "when"
                            text: qsTr("Saved %1").arg(pane.dayText(entry.day, translator.language))
                            color: pane.muted
                            font.pixelSize: 12
                        }
                    }

                    Label {
                        Layout.fillWidth: true
                        Layout.leftMargin: 20
                        visible: entry.note !== ""
                        text: entry.note
                        color: pane.muted
                        font.pixelSize: 12
                        maximumLineCount: 2
                        elide: Text.ElideRight
                        wrapMode: Text.Wrap
                    }

                    Flow {
                        Layout.fillWidth: true
                        Layout.leftMargin: 20
                        visible: entry.links.length > 0 || entry.tags.length > 0
                        spacing: 8

                        Repeater {
                            model: entry.links
                            delegate: Label {
                                required property string modelData
                                text: "↗ " + modelData
                                color: theme.accent
                                font.pixelSize: 12
                                font.underline: linkMouse.containsMouse
                                MouseArea {
                                    id: linkMouse
                                    anchors.fill: parent
                                    hoverEnabled: true
                                    cursorShape: Qt.PointingHandCursor
                                    onClicked: Qt.openUrlExternally(parent.modelData)
                                }
                            }
                        }
                        Label {
                            visible: entry.tags.length > 0
                            text: entry.tags.map(tag => "#" + tag).join(" ")
                            color: pane.muted
                            font.pixelSize: 12
                        }
                    }
                }
            }
        }

        Label {
            Layout.fillWidth: true
            visible: pane.entries.count > 0
            text: qsTr("Enter edits notes, R returns the item to the matrix, Delete sends it to the trash, and Esc goes back.")
            color: pane.muted
            font.pixelSize: 12
            wrapMode: Text.Wrap
        }
    }

    ColumnLayout {
        anchors.centerIn: parent
        width: Math.min(parent.width - 48, 440)
        visible: pane.entries.count === 0
        spacing: 6

        Label {
            objectName: "empty"
            Layout.fillWidth: true
            text: pane.entries.totalCount === 0 ? qsTr("Nothing saved yet") : qsTr("No saved items found")
            font.bold: true
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.Wrap
        }
        Label {
            Layout.fillWidth: true
            text: pane.entries.totalCount === 0
                      ? qsTr("Press B on an incomplete task to keep its notes and links outside the matrix.")
                      : qsTr("Try a different title, note, or tag.")
            color: pane.muted
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.Wrap
        }
    }
}
