import QtQuick
import QtQuick.Controls
import Marquee 3.0

// The inline editor of the Media Servers section: an address (and an
// optional name) for a new server, a 6-digit pairing code, or a token made
// on the server. It holds the keys while open: Return submits, Escape
// cancels, Tab moves between the fields. What it collects goes straight to
// `RemoteServers`; nothing is kept here after it closes.
Rectangle {
    id: root

    // "add", "code" or "token".
    property string mode: ""
    property bool leanBack: false

    signal submitted(string text, string name)
    signal cancelled()

    readonly property string title: root.mode === "add" ? qsTr("Add a media server")
        : root.mode === "code" ? qsTr("Enter the pairing code")
        : qsTr("Enter a device token")
    readonly property string hint: root.mode === "add"
        ? qsTr("An address such as media.example.com:8420, http://192.0.2.10:8420 or https://media.example.com. Use https:// for a tunnel over the internet.")
        : root.mode === "code"
            ? qsTr("Marquee's server prints the code on its console; Tape Machine's console makes one under Devices.")
            : qsTr("A token the server made for this device. It is stored on this computer only, readable by you alone.")

    function begin() {
        primaryField.text = ""
        nameField.text = ""
        Qt.callLater(function() { primaryField.forceActiveFocus() })
    }

    // Gives the keys back: a field keeps its focus inside the page's focus
    // scope after the editor hides, and the scope would hand the remote
    // straight back to it.
    function end() {
        primaryField.focus = false
        nameField.focus = false
    }

    function submit() {
        const text = primaryField.text
        const name = nameField.text
        primaryField.text = ""
        nameField.text = ""
        root.submitted(text, name)
    }

    implicitHeight: content.implicitHeight + 32
    radius: Theme.radiusMD
    color: Theme.surfaceElevated
    border.width: 1
    border.color: Qt.rgba(Theme.structuralFocus.r, Theme.structuralFocus.g,
                          Theme.structuralFocus.b, 0.5)

    Keys.onEscapePressed: event => {
        root.cancelled()
        event.accepted = true
    }

    Column {
        id: content
        x: 16
        y: 16
        width: parent.width - 32
        spacing: 10

        Text {
            objectName: "serverEditorTitle"
            text: root.title
            color: Theme.textPrimary
            font.pixelSize: 14
            font.weight: Font.DemiBold
        }

        Text {
            width: parent.width
            text: root.hint
            color: Theme.textSecondary
            font.pixelSize: 12
            wrapMode: Text.WordWrap
        }

        TextField {
            id: primaryField
            width: content.width
            color: Theme.textPrimary
            placeholderTextColor: Theme.textTertiary
            selectByMouse: true
            font.pixelSize: 14
            background: Rectangle {
                radius: 8
                color: Theme.surfaceLayer
                border.width: parent.activeFocus ? 2 : 1
                border.color: parent.activeFocus ? Theme.structuralFocus
                                                 : Qt.rgba(1, 1, 1, 0.12)
            }
            Keys.onReturnPressed: root.submit()
            Keys.onEnterPressed: root.submit()
            Keys.onEscapePressed: event => {
                root.cancelled()
                event.accepted = true
            }
            objectName: "serverEditorField"
            placeholderText: root.mode === "add" ? qsTr("Server address")
                : root.mode === "code" ? qsTr("6-digit code") : qsTr("Token")
            echoMode: root.mode === "token" ? TextInput.Password : TextInput.Normal
            inputMethodHints: root.mode === "code" ? Qt.ImhDigitsOnly
                : (root.mode === "add" ? Qt.ImhUrlCharactersOnly | Qt.ImhNoAutoUppercase
                                        : Qt.ImhSensitiveData | Qt.ImhNoPredictiveText)
            maximumLength: root.mode === "code" ? 6 : 512
        }

        TextField {
            id: nameField
            width: content.width
            color: Theme.textPrimary
            placeholderTextColor: Theme.textTertiary
            selectByMouse: true
            font.pixelSize: 14
            background: Rectangle {
                radius: 8
                color: Theme.surfaceLayer
                border.width: parent.activeFocus ? 2 : 1
                border.color: parent.activeFocus ? Theme.structuralFocus
                                                 : Qt.rgba(1, 1, 1, 0.12)
            }
            Keys.onReturnPressed: root.submit()
            Keys.onEnterPressed: root.submit()
            Keys.onEscapePressed: event => {
                root.cancelled()
                event.accepted = true
            }
            objectName: "serverEditorName"
            visible: root.mode === "add"
            height: visible ? implicitHeight : 0
            placeholderText: qsTr("Name, such as Living Room (optional)")
            maximumLength: 60
        }

        Row {
            spacing: 10

            Rectangle {
                objectName: "serverEditorSave"
                width: saveLabel.width + 32
                height: saveLabel.height + 14
                radius: height / 2
                color: Theme.accentPrimary

                Text {
                    id: saveLabel
                    anchors.centerIn: parent
                    text: root.mode === "add" ? qsTr("Add") : qsTr("Save")
                    color: "white"
                    font.pixelSize: 13
                    font.weight: Font.DemiBold
                }

                TapHandler { onTapped: root.submit() }
            }

            Rectangle {
                objectName: "serverEditorCancel"
                width: cancelLabel.width + 32
                height: cancelLabel.height + 14
                radius: height / 2
                color: Theme.surfaceLayer

                Text {
                    id: cancelLabel
                    anchors.centerIn: parent
                    text: qsTr("Cancel")
                    color: Theme.textSecondary
                    font.pixelSize: 13
                    font.weight: Font.Medium
                }

                TapHandler { onTapped: root.cancelled() }
            }
        }
    }
}
