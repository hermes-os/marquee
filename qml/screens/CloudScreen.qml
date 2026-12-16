import QtQuick
import Marquee 3.0

// Tape Machine's cloud library (v3's own surface): search what the server
// can fetch, request a title with one Select, and watch the acquisition and
// ingest queue. C++ owns the requests, the queue and the catalog refresh
// that follows a finished ingest (CloudLibrary); this screen draws them.
//
// One focus authority, this scope's key handler, walks the zones in
// reading order: the Movies/Shows choice, the query and its on-screen
// keyboard, the season of an open show, the results, and the queue. Letters
// typed on a keyboard go to the query from anywhere on the screen.
//
// A show opens rather than being requested: Select on a show lists its
// first season's packs, Left and Right on the season step through seasons,
// and Back closes the show again.
FocusScope {
    id: root
    focus: true

    signal requestSidebarFocus()

    readonly property var cloud: appController.cloud
    property bool leanBack: appController.settings.leanBackMode
    property bool reduceMotion: appController.settings.reduceMotion

    // "kind", "keyboard", "season", "results" or "queue".
    property string zone: "keyboard"
    property int kindIndex: root.cloud.searchKind === "show" ? 1 : 0
    property int keyboardRow: 1
    property int keyboardColumn: 0
    property int resultIndex: 0
    property int jobIndex: 0
    property string query: ""
    // The job a first Select on an active job armed; a second cancels it.
    property string cancelArmed: ""

    readonly property var results: root.cloud.results
    readonly property var jobs: root.cloud.jobs
    readonly property bool showOpen: root.cloud.showTitle.length > 0
    readonly property real outerPadding: Theme.outerPadding(root.leanBack)

    onActiveFocusChanged: {
        if (!root.activeFocus) {
            root.cancelArmed = ""
        }
    }

    function search() {
        if (root.query.trim().length > 0) {
            root.cloud.search(root.query)
            root.resultIndex = 0
        }
    }

    function requestResult(index) {
        const result = root.results[index]
        root.cloud.request(index)
        if (result !== undefined && result.action === "open") {
            root.zone = "season"
        }
    }

    function applyKey(kind, value) {
        switch (kind) {
        case "character":
            root.query += value.toLowerCase()
            break
        case "space":
            root.query += " "
            break
        case "delete":
            root.query = root.query.slice(0, -1)
            break
        case "clear":
            root.query = ""
            break
        case "done":
            root.search()
            if (root.results.length > 0) {
                root.zone = "results"
            }
            break
        }
    }

    function leaveDown(fromZone) {
        if (fromZone === "keyboard" && root.showOpen) {
            root.zone = "season"
        } else if (fromZone !== "results" && root.results.length > 0) {
            root.zone = "results"
            root.resultIndex = Math.min(root.resultIndex, root.results.length - 1)
        } else if (root.jobs.length > 0) {
            root.zone = "queue"
            root.jobIndex = Math.min(root.jobIndex, root.jobs.length - 1)
        }
    }

    Keys.onPressed: event => {
        switch (event.key) {
        case Qt.Key_Escape:
        case Qt.Key_Back:
            if (root.showOpen) {
                root.cloud.leaveShow()
                root.zone = root.results.length > 0 ? "results" : "keyboard"
            } else {
                root.requestSidebarFocus()
            }
            event.accepted = true
            return
        case Qt.Key_Backspace:
            root.query = root.query.slice(0, -1)
            event.accepted = true
            return
        }

        if (root.zone === "kind") {
            switch (event.key) {
            case Qt.Key_Left:
                if (root.kindIndex === 0) {
                    root.requestSidebarFocus()
                } else {
                    root.cloud.searchKind = "movie"
                }
                event.accepted = true
                return
            case Qt.Key_Right:
                root.cloud.searchKind = "show"
                event.accepted = true
                return
            case Qt.Key_Down:
                root.zone = "keyboard"
                event.accepted = true
                return
            case Qt.Key_Return:
            case Qt.Key_Enter:
                root.search()
                event.accepted = true
                return
            }
        } else if (root.zone === "keyboard") {
            const directions = { [Qt.Key_Left]: "left", [Qt.Key_Right]: "right",
                                 [Qt.Key_Up]: "up", [Qt.Key_Down]: "down" }
            const direction = directions[event.key]
            if (direction !== undefined) {
                const moved = keyboard.move(root.keyboardRow, root.keyboardColumn, direction)
                if (moved.exit === "sidebar") {
                    root.requestSidebarFocus()
                } else if (moved.exit === "field") {
                    root.zone = "kind"
                } else if (moved.exit === "results") {
                    root.leaveDown("keyboard")
                } else {
                    root.keyboardRow = moved.row
                    root.keyboardColumn = moved.column
                }
                event.accepted = true
                return
            }
            if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
                const key = keyboard.keyAt(root.keyboardRow, root.keyboardColumn)
                if (key !== null) {
                    root.applyKey(key.kind, key.value)
                }
                event.accepted = true
                return
            }
        } else if (root.zone === "season") {
            switch (event.key) {
            case Qt.Key_Left:
                root.cloud.stepSeason(-1)
                event.accepted = true
                return
            case Qt.Key_Right:
                root.cloud.stepSeason(1)
                event.accepted = true
                return
            case Qt.Key_Up:
                root.zone = "keyboard"
                event.accepted = true
                return
            case Qt.Key_Down:
            case Qt.Key_Return:
            case Qt.Key_Enter:
                root.leaveDown("season")
                event.accepted = true
                return
            }
        } else if (root.zone === "results") {
            switch (event.key) {
            case Qt.Key_Up:
                if (root.resultIndex > 0) {
                    root.resultIndex -= 1
                } else {
                    root.zone = root.showOpen ? "season" : "keyboard"
                }
                event.accepted = true
                return
            case Qt.Key_Down:
                if (root.resultIndex < root.results.length - 1) {
                    root.resultIndex += 1
                } else {
                    root.leaveDown("results")
                }
                event.accepted = true
                return
            case Qt.Key_Left:
                root.requestSidebarFocus()
                event.accepted = true
                return
            case Qt.Key_Return:
            case Qt.Key_Enter:
                root.requestResult(root.resultIndex)
                event.accepted = true
                return
            }
        } else if (root.zone === "queue") {
            switch (event.key) {
            case Qt.Key_Up:
                root.cancelArmed = ""
                if (root.jobIndex > 0) {
                    root.jobIndex -= 1
                } else if (root.results.length > 0) {
                    root.zone = "results"
                    root.resultIndex = root.results.length - 1
                } else {
                    root.zone = root.showOpen ? "season" : "keyboard"
                }
                event.accepted = true
                return
            case Qt.Key_Down:
                root.cancelArmed = ""
                root.jobIndex = Math.min(root.jobs.length - 1, root.jobIndex + 1)
                event.accepted = true
                return
            case Qt.Key_Left:
                root.requestSidebarFocus()
                event.accepted = true
                return
            case Qt.Key_Return:
            case Qt.Key_Enter: {
                const job = root.jobs[root.jobIndex]
                if (job !== undefined && job.active) {
                    if (root.cancelArmed === job.id) {
                        root.cloud.cancel(job.id)
                        root.cancelArmed = ""
                    } else {
                        root.cancelArmed = job.id
                    }
                }
                event.accepted = true
                return
            }
            }
        }

        // A keyboard's letters type into the query wherever the remote is.
        const typed = event.text
        if (typed.length === 1 && typed >= " " && typed !== "\u007f"
            && (event.modifiers & (Qt.ControlModifier | Qt.AltModifier | Qt.MetaModifier)) === 0) {
            root.query += typed
            event.accepted = true
        }
    }

    // The queue can shrink under the remote as jobs finish elsewhere.
    onJobsChanged: {
        root.jobIndex = Math.max(0, Math.min(root.jobIndex, root.jobs.length - 1))
        if (root.zone === "queue" && root.jobs.length === 0) {
            root.zone = "keyboard"
        }
    }
    onResultsChanged: {
        root.resultIndex = Math.max(0, Math.min(root.resultIndex, root.results.length - 1))
        if (root.zone === "results" && root.results.length === 0) {
            root.zone = root.showOpen ? "season" : "keyboard"
        }
    }
    onShowOpenChanged: {
        if (root.showOpen) {
            root.resultIndex = 0
        } else if (root.zone === "season") {
            root.zone = "keyboard"
        }
    }

    Flickable {
        id: scroller
        objectName: "cloudScroller"
        anchors.fill: parent
        contentWidth: width
        contentHeight: page.height + Theme.scaled(100, 150, root.leanBack)
        clip: true
        boundsBehavior: Flickable.StopAtBounds

        function reveal(item) {
            if (!item) {
                return
            }
            const top = item.mapToItem(scroller.contentItem, 0, 0).y
            const bottom = top + item.height
            const margin = 24
            if (top < contentY + margin) {
                contentY = Math.max(0, top - margin)
            } else if (bottom > contentY + height - margin) {
                contentY = Math.max(0, Math.min(contentHeight - height, bottom - height + margin))
            }
        }

        Behavior on contentY {
            enabled: !root.reduceMotion
            NumberAnimation { duration: Theme.motionNormal; easing.type: Easing.OutCubic }
        }

        Column {
            id: page
            x: root.outerPadding
            width: Math.min(Theme.scaled(1280, 1720, root.leanBack), scroller.width - 2 * root.outerPadding)
            topPadding: Theme.scaled(30, 46, root.leanBack)
            spacing: Theme.scaled(18, 26, root.leanBack)

            Column {
                spacing: Theme.scaled(6, 10, root.leanBack)

                Text {
                    objectName: "cloudTitle"
                    text: qsTr("Cloud Library")
                    color: Theme.textPrimary
                    font.pixelSize: Theme.scaled(32, 46, root.leanBack)
                    font.weight: Font.Bold
                }

                Text {
                    objectName: "cloudSubtitle"
                    text: qsTr("Find a title on %1 and add it to your library.").arg(root.cloud.serverName)
                    color: Theme.textSecondary
                    font.pixelSize: Theme.scaled(13, 19, root.leanBack)
                    font.weight: Font.Medium
                }
            }

            Row {
                id: kindRow
                objectName: "cloudKindRow"
                spacing: 10

                Repeater {
                    model: [qsTr("Movies"), qsTr("Shows")]

                    Rectangle {
                        required property int index
                        required property string modelData
                        readonly property bool chosen: root.kindIndex === index
                        readonly property bool focused: root.activeFocus && root.zone === "kind"
                            && chosen

                        objectName: "cloudKind" + index
                        width: kindLabel.width + 36
                        height: kindLabel.height + 16
                        radius: height / 2
                        color: chosen ? Qt.rgba(Theme.accentPrimary.r, Theme.accentPrimary.g,
                                                Theme.accentPrimary.b, 0.30)
                                      : Theme.surfaceElevated
                        border.width: focused ? 2 : 0
                        border.color: Theme.structuralFocus

                        Text {
                            id: kindLabel
                            anchors.centerIn: parent
                            text: parent.modelData
                            color: Theme.textPrimary
                            font.pixelSize: Theme.scaled(13, 19, root.leanBack)
                            font.weight: Font.DemiBold
                        }

                        TapHandler {
                            onTapped: root.cloud.searchKind = parent.index === 1 ? "show" : "movie"
                        }
                    }
                }
            }

            Rectangle {
                id: queryField
                objectName: "cloudQueryField"
                width: Math.min(page.width, keyboard.implicitWidth)
                height: Theme.scaled(40, 56, root.leanBack)
                radius: Theme.radiusMD
                color: Theme.surfaceLayer
                border.width: 1
                border.color: Qt.rgba(1, 1, 1, 0.1)

                Text {
                    objectName: "cloudQueryText"
                    anchors.fill: parent
                    anchors.leftMargin: 16
                    anchors.rightMargin: 16
                    verticalAlignment: Text.AlignVCenter
                    text: root.query.length > 0 ? root.query
                        : (root.cloud.searchKind === "show"
                           ? qsTr("Search for a show") : qsTr("Search for a movie, such as Heat 1995"))
                    color: root.query.length > 0 ? Theme.textPrimary : Theme.textTertiary
                    font.pixelSize: Theme.scaled(15, 21, root.leanBack)
                    elide: Text.ElideLeft
                }
            }

            RemoteSearchKeyboard {
                id: keyboard
                objectName: "cloudKeyboard"
                width: implicitWidth
                height: implicitHeight
                leanBack: root.leanBack
                focusRow: root.activeFocus && root.zone === "keyboard" ? root.keyboardRow : -1
                focusColumn: root.keyboardColumn
                onKeyPressed: (kind, value) => root.applyKey(kind, value)
            }

            Text {
                objectName: "cloudMessage"
                visible: text.length > 0
                width: page.width
                text: root.cloud.searching ? qsTr("Searching…") : root.cloud.message
                color: Theme.accentSecondary
                font.pixelSize: Theme.scaled(13, 18, root.leanBack)
                font.weight: Font.Medium
                wrapMode: Text.WordWrap
            }

            Row {
                id: seasonRow
                objectName: "cloudSeason"
                visible: root.showOpen
                spacing: 14

                readonly property bool focused: root.activeFocus && root.zone === "season"

                Rectangle {
                    objectName: "cloudSeasonPicker"
                    width: seasonLabel.width + 64
                    height: seasonLabel.height + 16
                    radius: height / 2
                    color: Qt.rgba(Theme.accentPrimary.r, Theme.accentPrimary.g, Theme.accentPrimary.b, 0.30)
                    border.width: seasonRow.focused ? 2 : 0
                    border.color: Theme.structuralFocus

                    Text {
                        anchors.left: parent.left
                        anchors.leftMargin: 14
                        anchors.verticalCenter: parent.verticalCenter
                        text: "\u2039"
                        color: root.cloud.season > 1 ? Theme.textPrimary : Theme.textTertiary
                        font.pixelSize: Theme.scaled(16, 22, root.leanBack)
                        font.weight: Font.Bold
                        TapHandler { onTapped: root.cloud.stepSeason(-1) }
                    }

                    Text {
                        id: seasonLabel
                        objectName: "cloudSeasonLabel"
                        anchors.centerIn: parent
                        text: qsTr("Season %1").arg(root.cloud.season)
                        color: Theme.textPrimary
                        font.pixelSize: Theme.scaled(13, 19, root.leanBack)
                        font.weight: Font.DemiBold
                    }

                    Text {
                        anchors.right: parent.right
                        anchors.rightMargin: 14
                        anchors.verticalCenter: parent.verticalCenter
                        text: "\u203A"
                        color: Theme.textPrimary
                        font.pixelSize: Theme.scaled(16, 22, root.leanBack)
                        font.weight: Font.Bold
                        TapHandler { onTapped: root.cloud.stepSeason(1) }
                    }
                }

                Text {
                    anchors.verticalCenter: parent.verticalCenter
                    text: qsTr("%1 · Back for all shows").arg(root.cloud.showTitle)
                    color: Theme.textSecondary
                    font.pixelSize: Theme.scaled(13, 18, root.leanBack)
                    font.weight: Font.Medium
                }
            }

            Column {
                objectName: "cloudResults"
                width: page.width
                spacing: 8
                visible: root.results.length > 0

                Text {
                    text: qsTr("Results")
                    color: Theme.textPrimary
                    font.pixelSize: Theme.scaled(18, 26, root.leanBack)
                    font.weight: Font.Bold
                }

                Repeater {
                    model: root.results

                    Rectangle {
                        id: resultRow
                        required property int index
                        required property var modelData
                        readonly property bool focused: root.activeFocus && root.zone === "results"
                            && root.resultIndex === index

                        objectName: "cloudResult"
                        width: page.width
                        height: resultLabels.height + 20
                        radius: Theme.radiusMD
                        color: focused ? Qt.rgba(Theme.structuralFocus.r, Theme.structuralFocus.g,
                                                 Theme.structuralFocus.b, 0.14)
                                       : Theme.surfaceLayer
                        border.width: focused ? 2 : 0
                        border.color: Theme.structuralFocus
                        onFocusedChanged: if (focused) scroller.reveal(resultRow)

                        Column {
                            id: resultLabels
                            anchors.left: parent.left
                            anchors.leftMargin: 16
                            anchors.right: requestLabel.left
                            anchors.rightMargin: 16
                            anchors.verticalCenter: parent.verticalCenter
                            spacing: 3

                            Text {
                                width: parent.width
                                text: resultRow.modelData.title
                                color: Theme.textPrimary
                                font.pixelSize: Theme.scaled(14, 20, root.leanBack)
                                font.weight: Font.DemiBold
                                elide: Text.ElideRight
                            }

                            Text {
                                width: parent.width
                                visible: text.length > 0
                                text: resultRow.modelData.detail
                                color: Theme.textSecondary
                                font.pixelSize: Theme.scaled(12, 17, root.leanBack)
                                elide: Text.ElideRight
                            }
                        }

                        Text {
                            id: requestLabel
                            anchors.right: parent.right
                            anchors.rightMargin: 16
                            anchors.verticalCenter: parent.verticalCenter
                            objectName: "cloudResultAction"
                            text: {
                                switch (resultRow.modelData.action) {
                                case "request": return qsTr("Request")
                                case "open": return qsTr("Seasons \u203A")
                                case "needsYear": return qsTr("Needs a year")
                                default: return qsTr("Unavailable")
                                }
                            }
                            color: resultRow.modelData.action === "request" || resultRow.modelData.action === "open"
                                ? Theme.accentBright : Theme.textTertiary
                            font.pixelSize: Theme.scaled(12, 17, root.leanBack)
                            font.weight: Font.DemiBold
                        }

                        TapHandler { onTapped: root.requestResult(resultRow.index) }
                    }
                }
            }

            Column {
                objectName: "cloudQueue"
                width: page.width
                spacing: 8

                Text {
                    text: qsTr("Queue")
                    color: Theme.textPrimary
                    font.pixelSize: Theme.scaled(18, 26, root.leanBack)
                    font.weight: Font.Bold
                }

                Text {
                    objectName: "cloudQueueEmpty"
                    visible: root.jobs.length === 0
                    text: qsTr("Nothing is being fetched. A requested title appears here until it is in your library.")
                    color: Theme.textTertiary
                    font.pixelSize: Theme.scaled(12, 17, root.leanBack)
                    width: page.width
                    wrapMode: Text.WordWrap
                }

                Repeater {
                    model: root.jobs

                    Rectangle {
                        id: jobRow
                        required property int index
                        required property var modelData
                        readonly property bool focused: root.activeFocus && root.zone === "queue"
                            && root.jobIndex === index

                        objectName: "cloudJob"
                        width: page.width
                        height: jobContent.height + 20
                        radius: Theme.radiusMD
                        color: focused ? Qt.rgba(Theme.structuralFocus.r, Theme.structuralFocus.g,
                                                 Theme.structuralFocus.b, 0.14)
                                       : Theme.surfaceLayer
                        border.width: focused ? 2 : 0
                        border.color: Theme.structuralFocus
                        onFocusedChanged: if (focused) scroller.reveal(jobRow)

                        Column {
                            id: jobContent
                            x: 16
                            anchors.verticalCenter: parent.verticalCenter
                            width: parent.width - 32
                            spacing: 6

                            Item {
                                width: parent.width
                                height: jobTitle.height

                                Text {
                                    id: jobTitle
                                    anchors.left: parent.left
                                    anchors.right: jobState.left
                                    anchors.rightMargin: 12
                                    text: jobRow.modelData.title
                                    color: Theme.textPrimary
                                    font.pixelSize: Theme.scaled(14, 20, root.leanBack)
                                    font.weight: Font.DemiBold
                                    elide: Text.ElideRight
                                }

                                Text {
                                    id: jobState
                                    objectName: "cloudJobState"
                                    anchors.right: parent.right
                                    text: root.cancelArmed === jobRow.modelData.id
                                        ? qsTr("Select again to cancel")
                                        : jobRow.modelData.stateLabel
                                    color: jobRow.modelData.succeeded ? Theme.accentBright
                                        : (jobRow.modelData.active ? Theme.textSecondary
                                                                   : Theme.accentSecondary)
                                    font.pixelSize: Theme.scaled(12, 17, root.leanBack)
                                    font.weight: Font.DemiBold
                                }
                            }

                            Rectangle {
                                objectName: "cloudJobProgress"
                                visible: jobRow.modelData.active
                                width: parent.width
                                height: 4
                                radius: 2
                                color: Qt.rgba(1, 1, 1, 0.1)

                                Rectangle {
                                    width: parent.width * Math.max(0, Math.min(1, jobRow.modelData.progress))
                                    height: parent.height
                                    radius: 2
                                    color: Theme.accentBright
                                }
                            }

                            Text {
                                width: parent.width
                                visible: text.length > 0
                                text: jobRow.modelData.message
                                color: Theme.textTertiary
                                font.pixelSize: Theme.scaled(11, 16, root.leanBack)
                                elide: Text.ElideRight
                            }
                        }
                    }
                }
            }
        }
    }
}
