import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material

// A primary action button filled with the theme's accent and using
// theme.accentForeground so both the fill and caption stay readable on any
// Omarchy palette, including the fallback yellow on dark surfaces.
Button {
    id: button

    highlighted: true
    Material.roundedScale: theme.radius

    contentItem: Label {
        text: button.text
        font: button.font
        color: button.enabled ? theme.accentForeground
                              : Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.5)
        horizontalAlignment: Text.AlignHCenter
        verticalAlignment: Text.AlignVCenter
    }
    background: Rectangle {
        implicitWidth: 64
        implicitHeight: 36
        radius: theme.radius
        color: !button.enabled
                   ? Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.12)
                   : button.down ? Qt.darker(theme.accent, 1.12)
                   : button.hovered ? Qt.lighter(theme.accent, 1.06)
                   : theme.accent
        border.width: button.visualFocus ? 2 : 0
        border.color: theme.foreground
    }
}
