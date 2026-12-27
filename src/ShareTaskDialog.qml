import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// Share / copy formatted task details (matching the web ShareTaskDialog):
// shows the formatted text preview, copies it to the system clipboard, or
// opens the desktop's mail client with a mailto: draft.
Dialog {
    id: share
    objectName: "shareTaskDialog"
    modal: true
    focus: true
    title: qsTr("Share task")
    Material.roundedScale: theme.radius
    background: Rectangle {
        color: theme.background
        border.color: theme.colors.selection
        radius: theme.radius
    }

    required property bool rightToLeft

    property string taskId: ""
    property string formattedText: ""
    property string emailProblem: ""
    readonly property color muted: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.62)

    function openFor(id) {
        const text = backend.formatTaskDetails(id, translator.language)
        if (text === "")
            return
        taskId = id
        formattedText = text
        recipientField.text = ""
        emailProblem = ""
        open()
    }
    function sendEmail() {
        const email = recipientField.text.trim()
        if (!backend.isValidShareEmail(email)) {
            emailProblem = qsTr("Enter a valid email address")
            return
        }
        emailProblem = ""
        const task = backend.task(taskId)
        const subject = encodeURIComponent(task.title || "GSD Task")
        const body = encodeURIComponent(formattedText)
        Qt.openUrlExternally("mailto:" + encodeURIComponent(email) + "?subject=" + subject + "&body=" + body)
        close()
    }

    onOpened: copyBtn.forceActiveFocus()

    contentItem: ColumnLayout {
        spacing: 10
        LayoutMirroring.enabled: share.rightToLeft
        LayoutMirroring.childrenInherit: true

        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: Math.min(200, previewArea.implicitHeight + 16)
            radius: Math.min(4, theme.radius)
            color: Qt.tint(theme.background, Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.05))
            border.color: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.16)
            clip: true

            Flickable {
                anchors.fill: parent
                anchors.margins: 8
                contentHeight: previewArea.implicitHeight
                clip: true
                boundsBehavior: Flickable.StopAtBounds

                Label {
                    id: previewArea
                    objectName: "sharePreview"
                    width: parent.width
                    text: share.formattedText
                    font.family: "monospace"
                    font.pixelSize: 12
                    wrapMode: Text.Wrap
                }
            }
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 8

            TextField {
                id: recipientField
                objectName: "shareEmailField"
                Layout.fillWidth: true
                placeholderText: qsTr("Recipient email (optional)")
                Material.roundedScale: theme.radius
                onTextEdited: share.emailProblem = ""
                onAccepted: share.sendEmail()
            }
            Chip {
                objectName: "shareSendEmailBtn"
                text: qsTr("Send email")
                on: false
                onClicked: share.sendEmail()
            }
        }
        Label {
            objectName: "shareEmailProblem"
            Layout.fillWidth: true
            visible: share.emailProblem !== ""
            text: share.emailProblem
            color: theme.colors.red || theme.accent
            font.pixelSize: 12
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
                onClicked: share.close()
            }
            AccentButton {
                id: copyBtn
                objectName: "shareCopyBtn"
                text: qsTr("Copy details")
                onClicked: {
                    backend.copyTaskDetails(share.taskId)
                    share.close()
                }
            }
        }
    }
}
