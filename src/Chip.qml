import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material

// A small choice among a few, such as "Today" beside a date field. The one
// that is in effect is filled with the accent.
AbstractButton {
    id: chip

    property bool on: false

    implicitWidth: caption.implicitWidth + 24
    implicitHeight: 30

    contentItem: Label {
        id: caption
        text: chip.text
        font.pixelSize: 13
        color: chip.on ? theme.accentForeground : theme.foreground
        horizontalAlignment: Text.AlignHCenter
        verticalAlignment: Text.AlignVCenter
    }
    background: Rectangle {
        radius: theme.radius
        color: chip.on ? theme.accent : "transparent"
        // The keyboard's place shows as a heavier outline.
        border.width: chip.visualFocus ? 2 : 1
        border.color: chip.on || chip.visualFocus ? theme.accent
                                                  : Qt.rgba(theme.foreground.r, theme.foreground.g,
                                                            theme.foreground.b, 0.35)
    }
}
