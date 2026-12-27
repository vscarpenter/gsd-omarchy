import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// Weekly sweep: one card at a time for tasks that are overdue, due soon and
// not marked urgent, untouched for 14+ days, saved over 30 days ago, or in
// Schedule without a due date.
Dialog {
    id: sweep
    objectName: "sweepDialog"
    width: Math.min(540, parent ? parent.width - 48 : 540)
    height: Math.min(implicitHeight, parent ? parent.height - 48 : 640)
    modal: true
    focus: true
    title: qsTr("Weekly sweep")
    Material.roundedScale: theme.radius
    background: Rectangle {
        color: theme.background
        border.color: theme.colors.selection
        radius: theme.radius
    }

    required property bool rightToLeft
    required property var quadrantInks
    required property var quadrantNames

    signal pickTopThree()

    readonly property var card: backend.sweepCard
    readonly property color muted: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.62)
    // "": main actions, "date": new/add date subform, "return": return to matrix subform
    property string submode: ""
    property int returnQuadrant: 0
    property string problemText: ""

    function openSweep() {
        submode = ""
        problemText = ""
        backend.startSweep()
        open()
    }
    function reasonText(reason) {
        if (reason === "overdue")
            return qsTr("Due date passed")
        if (reason === "escalating")
            return qsTr("Due soon, not marked urgent")
        if (reason === "stale")
            return qsTr("No changes in 14 days or more")
        if (reason === "saved")
            return qsTr("Saved over a month ago")
        return qsTr("No date yet")
    }
    function openDateForm() {
        sweepDateField.text = card.dueDate || backend.duePresets[0]
        sweepTimeField.text = card.dueTime || ""
        problemText = ""
        submode = "date"
        sweepDateField.forceActiveFocus()
    }
    function openReturnForm() {
        returnQuadrant = card.quadrant || 0
        sweepReturnDate.text = card.dueDate || ""
        sweepReturnTime.text = card.dueTime || ""
        problemText = ""
        submode = "return"
        sweepReturnDate.forceActiveFocus()
    }
    function applyDate() {
        problemText = backend.sweepSetDueDate(sweepDateField.text, sweepTimeField.text)
        if (problemText === "")
            submode = ""
    }
    function applyReturn() {
        problemText = backend.sweepReturnToMatrix(returnQuadrant, sweepReturnDate.text, sweepReturnTime.text)
        if (problemText === "")
            submode = ""
    }

    onCardChanged: {
        submode = ""
        problemText = ""
    }
    onClosed: backend.closeSweep()

    contentItem: ColumnLayout {
        spacing: 12
        LayoutMirroring.enabled: sweep.rightToLeft
        LayoutMirroring.childrenInherit: true

        // Active card view
        ColumnLayout {
            Layout.fillWidth: true
            visible: sweep.card.open === true && !sweep.card.finished
            spacing: 10

            RowLayout {
                Layout.fillWidth: true
                spacing: 8

                Label {
                    objectName: "sweepPosition"
                    text: qsTr("%1 of %2")
                              .arg((sweep.card.positionIndex || 1).toLocaleString(Qt.locale(), 'f', 0))
                              .arg((sweep.card.positionTotal || 1).toLocaleString(Qt.locale(), 'f', 0))
                    color: sweep.muted
                    font.pixelSize: 12
                    font.bold: true
                }
                Item { Layout.fillWidth: true }
                Label {
                    text: sweep.card.saved ? qsTr("Saved") : sweep.quadrantNames[sweep.card.quadrant || 0]
                    color: sweep.card.saved ? sweep.muted : sweep.quadrantInks[sweep.card.quadrant || 0]
                    font.pixelSize: 12
                    font.bold: true
                }
            }

            Rectangle {
                Layout.fillWidth: true
                implicitHeight: cardInner.implicitHeight + 24
                radius: Math.min(6, theme.radius)
                color: Qt.tint(theme.background, Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.05))
                border.color: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.16)

                ColumnLayout {
                    id: cardInner
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    anchors.margins: 12
                    spacing: 6

                    Label {
                        objectName: "sweepTitle"
                        Layout.fillWidth: true
                        text: sweep.card.title || ""
                        font.pixelSize: 17
                        font.bold: true
                        wrapMode: Text.Wrap
                    }
                    Label {
                        objectName: "sweepReason"
                        Layout.fillWidth: true
                        text: sweep.reasonText(sweep.card.reason || "")
                        color: sweep.card.reason === "overdue" ? (theme.colors.red || theme.accent) : sweep.muted
                        font.pixelSize: 13
                        wrapMode: Text.Wrap
                    }
                    Label {
                        Layout.fillWidth: true
                        visible: (sweep.card.note || "") !== ""
                        text: sweep.card.note || ""
                        color: sweep.muted
                        font.pixelSize: 12
                        maximumLineCount: 2
                        elide: Text.ElideRight
                        wrapMode: Text.Wrap
                    }
                }
            }

            // Primary actions per reason
            Flow {
                Layout.fillWidth: true
                visible: sweep.submode === ""
                spacing: 8

                Chip {
                    objectName: "sweepCompleteBtn"
                    visible: sweep.card.reason === "overdue" || sweep.card.reason === "escalating"
                             || sweep.card.reason === "stale"
                    text: qsTr("Complete")
                    on: false
                    onClicked: backend.sweepComplete()
                }
                Chip {
                    objectName: "sweepUrgentBtn"
                    visible: (sweep.card.reason === "overdue" || sweep.card.reason === "escalating")
                             && !sweep.card.urgent
                    text: qsTr("Mark urgent")
                    on: true
                    onClicked: backend.sweepMarkUrgent()
                }
                Chip {
                    objectName: "sweepDateBtn"
                    visible: sweep.card.reason !== "saved"
                    text: sweep.card.reason === "undated-schedule" ? qsTr("Add date") : qsTr("New date")
                    on: false
                    onClicked: sweep.openDateForm()
                }
                Chip {
                    objectName: "sweepReturnOpenBtn"
                    visible: sweep.card.reason === "saved"
                    text: qsTr("Return to matrix")
                    on: true
                    onClicked: sweep.openReturnForm()
                }
                Chip {
                    objectName: "sweepSaveBtn"
                    visible: sweep.card.reason === "overdue" || sweep.card.reason === "stale"
                             || sweep.card.reason === "undated-schedule"
                    text: qsTr("Save for later")
                    on: false
                    onClicked: backend.sweepMoveToSaved()
                }
                Chip {
                    objectName: "sweepDeleteBtn"
                    visible: sweep.card.reason === "overdue" || sweep.card.reason === "stale"
                             || sweep.card.reason === "saved"
                    text: qsTr("Delete")
                    on: false
                    onClicked: backend.sweepDelete()
                }
                Chip {
                    objectName: "sweepSkipBtn"
                    text: qsTr("Skip")
                    on: false
                    onClicked: backend.skipSweepCard()
                }
            }

            // Quadrant move row for stale and undated-schedule cards
            ColumnLayout {
                Layout.fillWidth: true
                visible: sweep.submode === ""
                         && (sweep.card.reason === "stale" || sweep.card.reason === "undated-schedule")
                spacing: 4

                Label {
                    text: qsTr("Move to quadrant")
                    color: sweep.muted
                    font.pixelSize: 12
                }
                Flow {
                    Layout.fillWidth: true
                    spacing: 8
                    Repeater {
                        model: 4
                        delegate: Chip {
                            required property int index
                            visible: index !== (sweep.card.quadrant || 0)
                            text: sweep.quadrantNames[index]
                            on: false
                            onClicked: backend.sweepMoveToQuadrant(index)
                        }
                    }
                }
            }

            // Inline new/add date subform
            ColumnLayout {
                Layout.fillWidth: true
                visible: sweep.submode === "date"
                spacing: 8

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 10
                    TextField {
                        id: sweepDateField
                        objectName: "sweepDateField"
                        Layout.fillWidth: true
                        placeholderText: qsTr("Due date")
                        maximumLength: 10
                        Material.roundedScale: theme.radius
                        onAccepted: sweep.applyDate()
                        Keys.onUpPressed: text = backend.shiftDate(text, 1)
                        Keys.onDownPressed: text = backend.shiftDate(text, -1)
                    }
                    TextField {
                        id: sweepTimeField
                        objectName: "sweepTimeField"
                        Layout.preferredWidth: 110
                        placeholderText: qsTr("Time")
                        maximumLength: 5
                        Material.roundedScale: theme.radius
                        onAccepted: sweep.applyDate()
                    }
                }
                Flow {
                    Layout.fillWidth: true
                    spacing: 8
                    Chip {
                        text: qsTr("Today")
                        on: sweepDateField.text.trim() === backend.duePresets[0]
                        onClicked: sweepDateField.text = backend.duePresets[0]
                    }
                    Chip {
                        text: qsTr("This week")
                        on: sweepDateField.text.trim() === backend.duePresets[1]
                        onClicked: sweepDateField.text = backend.duePresets[1]
                    }
                    Chip {
                        text: qsTr("Next week")
                        on: sweepDateField.text.trim() === backend.duePresets[2]
                        onClicked: sweepDateField.text = backend.duePresets[2]
                    }
                }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8
                    Item { Layout.fillWidth: true }
                    Button {
                        text: qsTr("Cancel")
                        flat: true
                        Material.roundedScale: theme.radius
                        onClicked: { sweep.submode = ""; sweep.problemText = "" }
                    }
                    AccentButton {
                        objectName: "sweepDateSave"
                        text: qsTr("Save")
                        onClicked: sweep.applyDate()
                    }
                }
            }

            // Inline return-to-matrix subform for old Saved cards
            ColumnLayout {
                Layout.fillWidth: true
                visible: sweep.submode === "return"
                spacing: 8

                Flow {
                    Layout.fillWidth: true
                    spacing: 8
                    Repeater {
                        model: 4
                        delegate: Chip {
                            required property int index
                            text: sweep.quadrantNames[index]
                            on: sweep.returnQuadrant === index
                            onClicked: sweep.returnQuadrant = index
                        }
                    }
                }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 10
                    TextField {
                        id: sweepReturnDate
                        Layout.fillWidth: true
                        placeholderText: qsTr("Due date")
                        maximumLength: 10
                        Material.roundedScale: theme.radius
                        onAccepted: sweep.applyReturn()
                    }
                    TextField {
                        id: sweepReturnTime
                        Layout.preferredWidth: 110
                        placeholderText: qsTr("Time")
                        maximumLength: 5
                        Material.roundedScale: theme.radius
                        onAccepted: sweep.applyReturn()
                    }
                }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8
                    Item { Layout.fillWidth: true }
                    Button {
                        text: qsTr("Cancel")
                        flat: true
                        Material.roundedScale: theme.radius
                        onClicked: { sweep.submode = ""; sweep.problemText = "" }
                    }
                    AccentButton {
                        objectName: "sweepReturnSave"
                        text: qsTr("Add to matrix")
                        onClicked: sweep.applyReturn()
                    }
                }
            }

            Label {
                Layout.fillWidth: true
                visible: sweep.problemText !== ""
                text: sweep.problemText
                color: theme.colors.red || theme.accent
                font.pixelSize: 12
                wrapMode: Text.Wrap
            }
        }

        // Finished / empty state
        ColumnLayout {
            Layout.fillWidth: true
            Layout.topMargin: 8
            Layout.bottomMargin: 8
            visible: sweep.card.finished === true
            spacing: 12

            Label {
                objectName: "sweepFinishedTitle"
                Layout.fillWidth: true
                text: (sweep.card.positionTotal || 0) > 0 ? qsTr("That's the sweep.")
                                                          : qsTr("Nothing needs a sweep right now.")
                font.pixelSize: 17
                font.bold: true
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.Wrap
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                Item { Layout.fillWidth: true }
                Button {
                    objectName: "sweepBackBtn"
                    text: qsTr("Back to the matrix")
                    flat: sweep.card.offersTopThree === true && (sweep.card.positionTotal || 0) > 0
                    Material.roundedScale: theme.radius
                    onClicked: sweep.close()
                }
                AccentButton {
                    objectName: "sweepPickTopThreeBtn"
                    visible: sweep.card.offersTopThree === true && (sweep.card.positionTotal || 0) > 0
                    text: qsTr("Pick today's top three")
                    onClicked: {
                        sweep.close()
                        sweep.pickTopThree()
                    }
                }
                Item { Layout.fillWidth: true }
            }
        }

        RowLayout {
            Layout.fillWidth: true
            visible: !sweep.card.finished
            spacing: 8
            Item { Layout.fillWidth: true }
            AccentButton {
                objectName: "sweepDoneBtn"
                text: qsTr("Done")
                onClicked: {
                    backend.finishSweep()
                    sweep.close()
                }
            }
        }
    }
}
