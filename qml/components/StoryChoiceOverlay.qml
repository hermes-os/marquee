import QtQuick
import Marquee 3.0

// The choice point of a branching film, drawn over the playing picture the
// way Netflix draws Bandersnatch's: a dark band rises at the bottom of the
// frame, the choices sit side by side in it with the remote's choice lit,
// and a white bar above them shrinks from both ends toward the middle as the
// time to choose runs out. Everything it shows comes from StorySession; it
// sends the pointer's hover and click back there and decides nothing.
//
// The released Swift app has no branching films, so there is no oracle
// surface: the layout follows Netflix's own (the choice band is a fifth of
// the frame, labels in capitals, the timer a thin white bar above them).
Item {
    id: root
    objectName: "storyChoiceOverlay"

    required property var story
    property bool leanBack: false
    property bool reduceMotion: false

    readonly property bool shown: root.story.choiceVisible
    readonly property real bandHeight: Math.max(root.height * 0.24,
                                                Theme.scaled(150, 220, root.leanBack))

    visible: opacity > 0
    opacity: root.shown ? 1 : 0
    // A choice taken (or timed out) fades with the remote's choice still lit,
    // so the viewer sees what the film is going to do.
    enabled: root.shown

    Behavior on opacity {
        enabled: !root.reduceMotion
        NumberAnimation {
            objectName: "storyChoiceFade"
            duration: Theme.motionPage
            easing.type: Easing.OutCubic
        }
    }

    Accessible.role: Accessible.Grouping
    Accessible.name: root.story.question

    Rectangle {
        id: band
        objectName: "storyChoiceBand"
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        height: root.bandHeight
        gradient: Gradient {
            GradientStop { position: 0.0; color: Qt.rgba(0, 0, 0, 0) }
            GradientStop { position: 0.35; color: Qt.rgba(0, 0, 0, 0.72) }
            GradientStop { position: 1.0; color: Qt.rgba(0, 0, 0, 0.9) }
        }
        // The picture behind the band is not the pointer's while it is up.
        MouseArea {
            anchors.fill: parent
            hoverEnabled: true
            acceptedButtons: Qt.AllButtons
        }
    }

    // The timer: full width of the choices when the question appears, gone
    // when the default is taken.
    Rectangle {
        id: timer
        objectName: "storyChoiceTimer"
        readonly property real fullWidth: Math.min(root.width * 0.62,
                                                   Theme.scaled(760, 1120, root.leanBack))
        anchors.horizontalCenter: parent.horizontalCenter
        y: band.y + band.height * 0.30
        width: timer.fullWidth * root.story.timeLeft
        height: Theme.scaled(4, 6, root.leanBack)
        radius: height / 2
        color: "white"
        visible: root.story.takenIndex < 0
    }

    Row {
        id: labels
        objectName: "storyChoiceRow"
        visible: !root.story.keypad
        anchors.horizontalCenter: parent.horizontalCenter
        y: timer.y + timer.height + Theme.scaled(18, 26, root.leanBack)
        spacing: Theme.scaled(28, 44, root.leanBack)

        Repeater {
            model: root.story.keypad ? [] : root.story.choices

            delegate: Rectangle {
                id: choice
                required property int index
                required property string modelData
                readonly property bool lit: root.story.takenIndex >= 0
                    ? root.story.takenIndex === choice.index
                    : root.story.selectedIndex === choice.index
                objectName: "storyChoice" + choice.index
                width: Math.max(label.implicitWidth + 2 * Theme.scaled(26, 38, root.leanBack),
                                Theme.scaled(220, 320, root.leanBack))
                height: label.implicitHeight + 2 * Theme.scaled(14, 20, root.leanBack)
                radius: Theme.radiusSM
                color: choice.lit ? Qt.rgba(1, 1, 1, 0.14) : "transparent"
                border.width: choice.lit ? 2 : 1
                border.color: choice.lit
                    ? (root.story.takenIndex >= 0 ? Theme.accentSecondary : "white")
                    : Qt.rgba(1, 1, 1, 0.28)
                scale: choice.lit ? Theme.controlFocusScale : 1.0

                Behavior on scale {
                    enabled: !root.reduceMotion
                    NumberAnimation { duration: Theme.motionFast; easing.type: Easing.OutCubic }
                }

                Text {
                    id: label
                    objectName: "storyChoiceLabel" + choice.index
                    anchors.centerIn: parent
                    text: choice.modelData
                    color: choice.lit ? "white" : Qt.rgba(1, 1, 1, 0.62)
                    font.pixelSize: Theme.scaled(22, 34, root.leanBack)
                    font.weight: Font.DemiBold
                    font.letterSpacing: Theme.scaled(1.1, 1.7, root.leanBack)
                }

                HoverHandler {
                    onHoveredChanged: {
                        if (hovered) {
                            root.story.highlight(choice.index)
                        }
                    }
                }
                TapHandler {
                    onTapped: root.story.choose(choice.index)
                }

                Accessible.role: Accessible.Button
                Accessible.name: choice.modelData
            }
        }
    }

    // The phone in Bandersnatch asks for a number: five places for the
    // digits typed so far, and the ten keys the remote walks.
    Column {
        id: keypad
        objectName: "storyKeypad"
        visible: root.story.keypad
        anchors.horizontalCenter: parent.horizontalCenter
        y: timer.y + timer.height + Theme.scaled(12, 18, root.leanBack)
        spacing: Theme.scaled(10, 14, root.leanBack)

        Row {
            anchors.horizontalCenter: parent.horizontalCenter
            spacing: Theme.scaled(10, 14, root.leanBack)
            Repeater {
                model: root.story.codeLength
                delegate: Text {
                    required property int index
                    text: index < root.story.typedDigits.length
                        ? root.story.typedDigits.charAt(index) : "\u2013"
                    color: "white"
                    font.pixelSize: Theme.scaled(26, 38, root.leanBack)
                    font.weight: Font.DemiBold
                    font.family: "monospace"
                }
            }
        }

        Row {
            anchors.horizontalCenter: parent.horizontalCenter
            spacing: Theme.scaled(8, 12, root.leanBack)
            Repeater {
                model: 10
                delegate: Rectangle {
                    id: key
                    required property int index
                    readonly property bool lit: root.story.selectedIndex === key.index
                    objectName: "storyKey" + key.index
                    width: Theme.scaled(44, 64, root.leanBack)
                    height: width
                    radius: width / 2
                    color: key.lit ? Qt.rgba(1, 1, 1, 0.18) : "transparent"
                    border.width: key.lit ? 2 : 1
                    border.color: key.lit ? "white" : Qt.rgba(1, 1, 1, 0.28)
                    Text {
                        anchors.centerIn: parent
                        text: key.index
                        color: "white"
                        font.pixelSize: Theme.scaled(18, 26, root.leanBack)
                        font.weight: Font.DemiBold
                    }
                    HoverHandler {
                        onHoveredChanged: {
                            if (hovered) {
                                root.story.highlight(key.index)
                            }
                        }
                    }
                    TapHandler {
                        onTapped: root.story.typeDigit(key.index)
                    }
                    Accessible.role: Accessible.Button
                    Accessible.name: String(key.index)
                }
            }
        }
    }
}
