import QtQuick
import Marquee 3.0

// The notice Home keeps while part of the library cannot be read: a drive that
// is unplugged or a mount that is down. The released app has no such notice;
// it keeps listing a missing volume's titles from a snapshot. Here the titles
// of a missing folder are withheld (reaching their files can block the whole
// interface for the drive's device timeout), so the viewer is told which
// folder is missing and what to do about it, for as long as it is missing.
// It is plain text with no control: Settings is one sidebar stop away.
Rectangle {
    id: root

    // The folders as configured, in the order the scan reported them.
    property var roots: []
    // The media servers (by name) the last sync could not reach. Their
    // titles stay listed; the notice says why they do not play.
    property var servers: []
    // The media servers (by name) that read as reachable but cannot read a
    // drive of theirs (`ApplicationController::serversWithOfflineDrives`).
    // That drive's titles stay listed too.
    property var drives: []
    // The media servers that answer but need something put right in
    // Settings, one line each: the name and what Settings says of it
    // (`ApplicationController::serversNeedingAttention`). Their titles stay
    // listed too.
    property var attention: []
    property bool leanBack: false

    // How many names a part lists before the rest are counted.
    readonly property int listedLimit: 3
    // One part per kind of trouble, each with its own heading, names and
    // advice, so a name is never read under another kind's heading.
    readonly property var sections: {
        const parts = []
        if (root.roots.length > 0) {
            parts.push({
                glyph: "externaldrive",
                names: root.roots,
                title: root.roots.length === 1
                    ? qsTr("Library folder not available")
                    : qsTr("%1 library folders not available").arg(root.roots.length),
                hint: qsTr("Plug the drive in and rescan in Settings, or change the library folders in Settings.")
            })
        }
        if (root.servers.length > 0) {
            parts.push({
                glyph: "network",
                names: root.servers,
                title: root.servers.length === 1
                    ? qsTr("Media server unreachable")
                    : qsTr("%1 media servers unreachable").arg(root.servers.length),
                hint: qsTr("Its titles and your progress are kept, and play again when it answers. Check the server or the network in Settings.")
            })
        }
        if (root.drives.length > 0) {
            parts.push({
                glyph: "externaldrive",
                names: root.drives,
                title: root.drives.length === 1
                    ? qsTr("A media server drive is offline")
                    : qsTr("%1 media servers have a drive offline").arg(root.drives.length),
                hint: root.drives.length === 1
                    ? qsTr("The titles on that drive and your progress are kept, and play again once the server can read it.")
                    : qsTr("The titles on those drives and your progress are kept, and play again once the servers can read them.")
            })
        }
        if (root.attention.length > 0) {
            parts.push({
                glyph: "network",
                names: root.attention,
                // A line says what is wrong, so it wraps rather than elides.
                wraps: true,
                title: root.attention.length === 1
                    ? qsTr("A media server needs attention")
                    : qsTr("%1 media servers need attention").arg(root.attention.length),
                // Each line says what to put right; the hint says where.
                hint: root.attention.length === 1
                    ? qsTr("Its titles and your progress are kept, and play again once it connects. See it in Settings, under Media Servers.")
                    : qsTr("Their titles and your progress are kept, and play again once they connect. See them in Settings, under Media Servers.")
            })
        }
        return parts.map(part => Object.assign(part, {
            listed: part.names.slice(0, root.listedLimit),
            more: Math.max(0, part.names.length - root.listedLimit)
        }))
    }
    // The whole notice as one string, for assistive technology and for tests.
    readonly property string text: root.sections.map(part => {
        const lines = [part.title].concat(part.listed)
        if (part.more > 0) {
            lines.push(qsTr("and %1 more").arg(part.more))
        }
        lines.push(part.hint)
        return lines.join("\n")
    }).join("\n")

    readonly property real padding: Theme.scaled(14, 20, root.leanBack)

    implicitHeight: content.implicitHeight + 2 * root.padding
    radius: Theme.scaled(10, 14, root.leanBack)
    color: Theme.surfaceElevated
    border.width: 1
    border.color: Qt.rgba(Theme.accentSecondary.r, Theme.accentSecondary.g,
                          Theme.accentSecondary.b, 0.34)

    Accessible.role: Accessible.StaticText
    Accessible.name: root.text

    Row {
        id: content

        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.margins: root.padding
        spacing: Theme.scaled(12, 18, root.leanBack)

        MarqueeSymbol {
            id: glyph
            objectName: "libraryNoticeGlyph"

            symbol: root.sections.length > 0 ? root.sections[0].glyph : "externaldrive"
            pointSize: Theme.scaled(20, 28, root.leanBack)
            color: Theme.accentSecondary
        }

        Column {
            width: content.width - glyph.width - content.spacing
            spacing: Theme.scaled(10, 14, root.leanBack)

            Repeater {
                model: root.sections

                Column {
                    id: part

                    required property var modelData

                    width: parent.width
                    spacing: Theme.scaled(3, 5, root.leanBack)

                    Text {
                        objectName: "libraryNoticeTitle"
                        width: parent.width
                        text: modelData.title
                        color: Theme.textPrimary
                        font.pixelSize: Theme.scaled(14, 20, root.leanBack)
                        font.weight: Font.DemiBold
                        // A heading reads whole: on a narrow notice it takes
                        // a second line rather than losing its end.
                        wrapMode: Text.Wrap
                    }

                    Repeater {
                        model: modelData.listed

                        Text {
                            required property string modelData

                            objectName: "libraryNoticePath"
                            width: parent.width
                            text: modelData
                            color: Theme.textSecondary
                            font.pixelSize: Theme.scaled(12, 17, root.leanBack)
                            // The end of a path says which folder, its start
                            // says which drive; both are kept.
                            elide: part.modelData.wraps ? Text.ElideNone : Text.ElideMiddle
                            wrapMode: part.modelData.wraps ? Text.Wrap : Text.NoWrap
                        }
                    }

                    Text {
                        objectName: "libraryNoticeMore"
                        width: parent.width
                        visible: modelData.more > 0
                        height: visible ? implicitHeight : 0
                        text: qsTr("and %1 more").arg(modelData.more)
                        color: Theme.textSecondary
                        font.pixelSize: Theme.scaled(12, 17, root.leanBack)
                    }

                    Text {
                        objectName: "libraryNoticeHint"
                        width: parent.width
                        text: modelData.hint
                        color: Theme.textTertiary
                        font.pixelSize: Theme.scaled(12, 17, root.leanBack)
                        wrapMode: Text.Wrap
                    }
                }
            }
        }
    }
}
