import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// Honest review dashboard: active and completed counts, completion rate,
// tracked time, created-vs-completed trend (7, 30, or 90 days), per-quadrant
// distribution and completion rates, top tags, and upcoming deadlines.
Dialog {
    id: dash
    objectName: "dashboardDialog"
    width: Math.min(680, parent ? parent.width - 48 : 680)
    height: Math.min(implicitHeight, parent ? parent.height - 48 : 660)
    modal: true
    focus: true
    title: qsTr("Dashboard")
    Material.roundedScale: theme.radius
    background: Rectangle {
        color: theme.background
        border.color: theme.colors.selection
        radius: theme.radius
    }

    required property bool rightToLeft
    required property var quadrantInks
    required property var quadrantNames

    signal openOverdue()
    signal openTask(string taskId)
    signal openSweep()

    readonly property var stats: backend.dashboardStats
    readonly property color muted: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.62)
    readonly property var streakLabels: [qsTr("6d"), qsTr("5d"), qsTr("4d"), qsTr("3d"), qsTr("2d"), qsTr("1d"), qsTr("Today")]

    function digits(count, language) {
        return Number(count || 0).toLocaleString(Qt.locale(), 'f', 0)
    }
    function verdictLead(completedWeek, language) {
        const n = Number(completedWeek || 0)
        return n === 0 ? qsTr("Nothing completed this week.")
                       : qsTr("You completed %Ln tasks this week.", "", n)
    }
    function verdictObservation(active, overdue, undated, language) {
        const a = Number(active || 0)
        const o = Number(overdue || 0)
        const u = Number(undated || 0)
        if (a === 0)
            return qsTr("Nothing is still open.")
        if (o > 0)
            return qsTr("%Ln tasks are past their due date.", "", o)
        if (u > 0)
            return qsTr("%1 of %Ln tasks still open have no due date.", "", a).arg(digits(u, language))
        return qsTr("%Ln tasks still open, each with a due date.", "", a)
    }

    onStatsChanged: trendCanvas.requestPaint()
    onOpened: {
        dashFlick.contentY = 0
        trendCanvas.requestPaint()
        dashDone.forceActiveFocus()
    }

    contentItem: Flickable {
        id: dashFlick
        implicitHeight: dashRows.implicitHeight
        contentHeight: dashRows.implicitHeight
        clip: true
        boundsBehavior: Flickable.StopAtBounds

        ScrollBar.vertical: ScrollBar {
            parent: dashFlick.parent
            anchors.top: dashFlick.top
            anchors.bottom: dashFlick.bottom
            anchors.left: dashFlick.right
            anchors.leftMargin: 6
            policy: dashFlick.contentHeight > dashFlick.height ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff
        }

        ColumnLayout {
            id: dashRows
            width: dashFlick.width
            spacing: 12
            LayoutMirroring.enabled: dash.rightToLeft
            LayoutMirroring.childrenInherit: true

            Shortcut { sequence: "G"; enabled: dash.opened; onActivated: dash.close() }

            // Empty state
            ColumnLayout {
                Layout.fillWidth: true
                Layout.topMargin: 16
                Layout.bottomMargin: 16
                visible: (dash.stats.total || 0) === 0
                spacing: 6

                Label {
                    objectName: "dashboardEmpty"
                    Layout.fillWidth: true
                    text: qsTr("Nothing to chart yet")
                    font.bold: true
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.Wrap
                }
                Label {
                    Layout.fillWidth: true
                    text: qsTr("Capture and complete tasks to see your progress here.")
                    color: dash.muted
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.Wrap
                }
            }

            ColumnLayout {
                Layout.fillWidth: true
                visible: (dash.stats.total || 0) > 0
                spacing: 12

                // Weekly review verdict hero, matching the web ReviewVerdict.
                Rectangle {
                    Layout.fillWidth: true
                    implicitHeight: verdictCol.implicitHeight + 20
                    radius: Math.min(4, theme.radius)
                    color: Qt.tint(theme.background, Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.04))
                    border.color: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.14)

                    ColumnLayout {
                        id: verdictCol
                        anchors.fill: parent
                        anchors.margins: 10
                        spacing: 4

                        Label {
                            text: qsTr("Weekly review")
                            color: dash.muted
                            font.pixelSize: 11
                            font.bold: true
                        }
                        Label {
                            objectName: "dashboardVerdictLead"
                            Layout.fillWidth: true
                            text: dash.verdictLead(dash.stats.completedThisWeek, translator.language)
                            font.pixelSize: 16
                            font.bold: true
                            wrapMode: Text.Wrap
                        }
                        Label {
                            objectName: "dashboardVerdictObservation"
                            Layout.fillWidth: true
                            text: dash.verdictObservation(dash.stats.active, dash.stats.overdueCount,
                                                          dash.stats.noDueDateCount, translator.language)
                            color: dash.muted
                            font.pixelSize: 13
                            wrapMode: Text.Wrap
                        }
                    }
                }

                // Overdue banner
                Rectangle {
                    objectName: "dashboardOverdueBanner"
                    Layout.fillWidth: true
                    visible: (dash.stats.overdueCount || 0) > 0
                    implicitHeight: overdueRow.implicitHeight + 16
                    radius: Math.min(4, theme.radius)
                    color: Qt.tint(theme.background, Qt.rgba(1, 0.2, 0.2, 0.12))
                    border.color: theme.colors.red || theme.accent

                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        onClicked: {
                            dash.close()
                            dash.openOverdue()
                        }
                    }
                    RowLayout {
                        id: overdueRow
                        anchors.fill: parent
                        anchors.margins: 8
                        anchors.leftMargin: 12
                        anchors.rightMargin: 12
                        Label {
                            Layout.fillWidth: true
                            text: qsTr("%Ln overdue tasks — inspect Overdue Backlog", "", dash.stats.overdueCount || 0)
                            color: theme.colors.red || theme.accent
                            font.bold: true
                            wrapMode: Text.Wrap
                        }
                    }
                }

                // 4 stat cards
                GridLayout {
                    Layout.fillWidth: true
                    columns: 4
                    columnSpacing: 10
                    rowSpacing: 8
                    uniformCellWidths: true

                    Repeater {
                        model: [
                            { name: "dashActive", label: qsTr("Active"), value: dash.digits(dash.stats.active, translator.language) },
                            { name: "dashCompleted", label: qsTr("Completed"), value: dash.digits(dash.stats.completed, translator.language) },
                            { name: "dashRate", label: qsTr("Completion rate"), value: dash.digits(dash.stats.ratePercent, translator.language) + "%" },
                            { name: "dashTracked", label: qsTr("Tracked"), value: (dash.stats.trackedMinutes || 0) > 0 ? backend.formatMinutes(dash.stats.trackedMinutes, translator.language) : "0m" }
                        ]
                        delegate: Rectangle {
                            required property var modelData
                            Layout.fillWidth: true
                            implicitHeight: cardCol.implicitHeight + 16
                            radius: Math.min(4, theme.radius)
                            color: Qt.tint(theme.background, Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.04))
                            border.color: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.14)

                            ColumnLayout {
                                id: cardCol
                                anchors.fill: parent
                                anchors.margins: 8
                                spacing: 2
                                Label {
                                    objectName: modelData.name
                                    Layout.fillWidth: true
                                    text: modelData.value
                                    font.pixelSize: 18
                                    font.bold: true
                                    elide: Text.ElideRight
                                }
                                Label {
                                    Layout.fillWidth: true
                                    text: modelData.label
                                    color: dash.muted
                                    font.pixelSize: 11
                                    elide: Text.ElideRight
                                }
                            }
                        }
                    }
                }

                // Streak & 7-day completion strip, matching web StreakIndicator.
                Rectangle {
                    Layout.fillWidth: true
                    implicitHeight: streakRow.implicitHeight + 20
                    radius: Math.min(4, theme.radius)
                    color: Qt.tint(theme.background, Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.04))
                    border.color: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.14)

                    RowLayout {
                        id: streakRow
                        anchors.fill: parent
                        anchors.margins: 10
                        spacing: 16

                        ColumnLayout {
                            spacing: 2
                            Label {
                                text: qsTr("Streak")
                                color: dash.muted
                                font.pixelSize: 11
                                font.bold: true
                            }
                            Label {
                                objectName: "dashStreak"
                                text: qsTr("%Ln days", "", dash.stats.currentStreak || 0)
                                font.pixelSize: 16
                                font.bold: true
                            }
                            Label {
                                objectName: "dashLongestStreak"
                                text: (dash.stats.longestStreak || 0) > 0
                                          ? qsTr("Best %Ln days", "", dash.stats.longestStreak || 0)
                                          : qsTr("No streak yet")
                                color: dash.muted
                                font.pixelSize: 11
                            }
                        }

                        Item { Layout.fillWidth: true }

                        RowLayout {
                            spacing: 12
                            Repeater {
                                model: dash.stats.last7Days || [false, false, false, false, false, false, false]
                                delegate: ColumnLayout {
                                    required property int index
                                    required property bool modelData
                                    spacing: 4

                                    Rectangle {
                                        Layout.alignment: Qt.AlignHCenter
                                        Layout.preferredWidth: 12
                                        Layout.preferredHeight: 12
                                        radius: 6
                                        color: parent.modelData
                                                   ? (theme.colors.green || theme.accent)
                                                   : Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.14)
                                        border.width: parent.index === 6 ? 2 : 0
                                        border.color: theme.accent
                                    }
                                    Label {
                                        Layout.alignment: Qt.AlignHCenter
                                        text: dash.streakLabels[parent.index] || ""
                                        color: parent.index === 6 ? theme.foreground : dash.muted
                                        font.bold: parent.index === 6
                                        font.pixelSize: 10
                                    }
                                }
                            }
                        }
                    }
                }

                // Trend window chips + Canvas chart
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8
                    Label {
                        text: qsTr("Created vs completed")
                        font.bold: true
                    }
                    Item { Layout.fillWidth: true }
                    Repeater {
                        model: [7, 30, 90]
                        delegate: Chip {
                            required property int modelData
                            objectName: "dashWindow-" + modelData
                            text: qsTr("%Ln days", "", modelData)
                            on: backend.dashboardWindow === modelData
                            onClicked: backend.dashboardWindow = modelData
                        }
                    }
                }

                Canvas {
                    id: trendCanvas
                    Layout.fillWidth: true
                    Layout.preferredHeight: 80
                    onPaint: {
                        const ctx = getContext("2d")
                        ctx.clearRect(0, 0, width, height)
                        const pts = dash.stats.trend || []
                        if (pts.length === 0)
                            return
                        let maxVal = 1
                        for (let i = 0; i < pts.length; ++i)
                            maxVal = Math.max(maxVal, pts[i].created || 0, pts[i].completed || 0)
                        const stepX = width / Math.max(1, pts.length - 1)
                        const pad = 4
                        const h = Math.max(1, height - pad * 2)

                        const drawLine = (key, stroke) => {
                            ctx.beginPath()
                            ctx.strokeStyle = stroke
                            ctx.lineWidth = 2
                            for (let i = 0; i < pts.length; ++i) {
                                const x = pts.length === 1 ? width / 2 : i * stepX
                                const y = pad + h * (1 - (pts[i][key] || 0) / maxVal)
                                if (i === 0)
                                    ctx.moveTo(x, y)
                                else
                                    ctx.lineTo(x, y)
                            }
                            ctx.stroke()
                        }
                        drawLine("created", dash.quadrantInks[1].toString())
                        drawLine("completed", (theme.colors.green || theme.accent).toString())
                    }
                }
                RowLayout {
                    spacing: 16
                    RowLayout {
                        spacing: 6
                        Rectangle { Layout.preferredWidth: 8; Layout.preferredHeight: 8; radius: 4; color: dash.quadrantInks[1] }
                        Label { text: qsTr("Created"); color: dash.muted; font.pixelSize: 12 }
                    }
                    RowLayout {
                        spacing: 6
                        Rectangle { Layout.preferredWidth: 8; Layout.preferredHeight: 8; radius: 4; color: theme.colors.green || theme.accent }
                        Label { text: qsTr("Completed"); color: dash.muted; font.pixelSize: 12 }
                    }
                }

                // Quadrant breakdown
                Label {
                    text: qsTr("By quadrant")
                    font.bold: true
                }
                Repeater {
                    model: dash.stats.quadrants || []
                    delegate: RowLayout {
                        id: qRow
                        required property var modelData
                        Layout.fillWidth: true
                        spacing: 10

                        Label {
                            Layout.preferredWidth: 100
                            text: dash.quadrantNames[qRow.modelData.quadrant]
                            color: dash.quadrantInks[qRow.modelData.quadrant]
                            font.bold: true
                            font.pixelSize: 13
                            elide: Text.ElideRight
                        }
                        Rectangle {
                            Layout.fillWidth: true
                            Layout.preferredHeight: 8
                            radius: 4
                            color: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.12)
                            Rectangle {
                                anchors.left: parent.left
                                anchors.top: parent.top
                                anchors.bottom: parent.bottom
                                width: parent.width * ((qRow.modelData.ratePercent || 0) / 100)
                                radius: 4
                                color: dash.quadrantInks[qRow.modelData.quadrant]
                            }
                        }
                        Label {
                            text: qsTr("%1 active · %2% done")
                                      .arg(dash.digits(qRow.modelData.active, translator.language))
                                      .arg(dash.digits(qRow.modelData.ratePercent, translator.language))
                                  + ((qRow.modelData.minutes || 0) > 0
                                         ? " · " + backend.formatMinutes(qRow.modelData.minutes, translator.language)
                                         : "")
                            color: dash.muted
                            font.pixelSize: 12
                        }
                    }
                }

                // Reflection prompts for Do First, Schedule, and Eliminate.
                ColumnLayout {
                    objectName: "dashboardPrompts"
                    Layout.fillWidth: true
                    spacing: 6

                    Label {
                        text: qsTr("See where your open tasks are")
                        font.bold: true
                    }
                    GridLayout {
                        Layout.fillWidth: true
                        columns: 3
                        columnSpacing: 10
                        rowSpacing: 8
                        uniformCellWidths: true

                        Repeater {
                            model: [
                                { q: 0, question: qsTr("What still needs an answer?") },
                                { q: 1, question: qsTr("What have you planned a time for?") },
                                { q: 3, question: qsTr("What can leave the list?") }
                            ]
                            delegate: Rectangle {
                                id: promptCard
                                required property var modelData
                                readonly property int activeCount: ((dash.stats.quadrants || [])[modelData.q] || {}).active || 0
                                Layout.fillWidth: true
                                Layout.fillHeight: true
                                implicitHeight: promptCol.implicitHeight + 16
                                radius: Math.min(4, theme.radius)
                                color: Qt.tint(theme.background, Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.03))
                                border.color: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.14)

                                ColumnLayout {
                                    id: promptCol
                                    anchors.fill: parent
                                    anchors.margins: 8
                                    spacing: 4

                                    Label {
                                        text: dash.quadrantNames[promptCard.modelData.q]
                                        color: dash.quadrantInks[promptCard.modelData.q]
                                        font.pixelSize: 11
                                        font.bold: true
                                    }
                                    Label {
                                        Layout.fillWidth: true
                                        text: promptCard.modelData.question
                                        font.pixelSize: 12
                                        font.bold: true
                                        wrapMode: Text.Wrap
                                    }
                                    Label {
                                        Layout.fillWidth: true
                                        text: qsTr("%Ln active tasks", "", promptCard.activeCount)
                                        color: dash.muted
                                        font.pixelSize: 11
                                    }
                                }
                            }
                        }
                    }
                }

                // Top tags
                ColumnLayout {
                    Layout.fillWidth: true
                    visible: (dash.stats.topTags || []).length > 0
                    spacing: 4

                    Label {
                        text: qsTr("Top tags")
                        font.bold: true
                    }
                    Repeater {
                        model: dash.stats.topTags || []
                        delegate: RowLayout {
                            required property var modelData
                            Layout.fillWidth: true
                            spacing: 8
                            Label {
                                Layout.fillWidth: true
                                text: "#" + modelData.tag
                                font.pixelSize: 13
                                elide: Text.ElideRight
                            }
                            Label {
                                text: dash.digits(modelData.completed, translator.language) + "/"
                                      + dash.digits(modelData.count, translator.language)
                                      + " (" + dash.digits(modelData.ratePercent, translator.language) + "%)"
                                color: dash.muted
                                font.pixelSize: 12
                            }
                        }
                    }
                }

                // Upcoming deadlines
                ColumnLayout {
                    Layout.fillWidth: true
                    visible: (dash.stats.upcoming || []).length > 0
                    spacing: 4

                    Label {
                        text: qsTr("Upcoming deadlines")
                        font.bold: true
                    }
                    Repeater {
                        model: dash.stats.upcoming || []
                        delegate: Rectangle {
                            id: upRow
                            required property var modelData
                            Layout.fillWidth: true
                            implicitHeight: 32
                            radius: Math.min(4, theme.radius)
                            color: upMouse.containsMouse
                                       ? Qt.tint(theme.background, Qt.rgba(theme.foreground.r, theme.foreground.g,
                                                                           theme.foreground.b, 0.08))
                                       : "transparent"

                            MouseArea {
                                id: upMouse
                                anchors.fill: parent
                                hoverEnabled: true
                                cursorShape: Qt.PointingHandCursor
                                onClicked: {
                                    dash.close()
                                    dash.openTask(upRow.modelData.id)
                                }
                            }
                            RowLayout {
                                anchors.fill: parent
                                anchors.leftMargin: 6
                                anchors.rightMargin: 6
                                spacing: 8
                                Rectangle {
                                    Layout.preferredWidth: 8
                                    Layout.preferredHeight: 8
                                    radius: 4
                                    color: dash.quadrantInks[upRow.modelData.quadrant]
                                }
                                Label {
                                    Layout.fillWidth: true
                                    text: upRow.modelData.title
                                    font.pixelSize: 13
                                    elide: Text.ElideRight
                                }
                                Label {
                                    text: upRow.modelData.dueDays === 0 ? qsTr("Due today")
                                        : upRow.modelData.dueDays === 1 ? qsTr("Due tomorrow")
                                        : upRow.modelData.dueDate
                                    color: upRow.modelData.dueDays === 0 ? theme.foreground : dash.muted
                                    font.bold: upRow.modelData.dueDays === 0
                                    font.pixelSize: 12
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    footer: Item {
        implicitHeight: dashFooter.implicitHeight + 18
        RowLayout {
            id: dashFooter
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.leftMargin: 24
            anchors.rightMargin: 24
            LayoutMirroring.enabled: dash.rightToLeft
            LayoutMirroring.childrenInherit: true

            Button {
                objectName: "dashboardSweepBtn"
                text: qsTr("Start weekly sweep")
                flat: true
                Material.roundedScale: theme.radius
                onClicked: {
                    dash.close()
                    dash.openSweep()
                }
            }
            Item { Layout.fillWidth: true }
            AccentButton {
                id: dashDone
                objectName: "dashboardDone"
                text: qsTr("Done")
                onClicked: dash.close()
            }
        }
    }
}
