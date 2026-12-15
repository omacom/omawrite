import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material

// Ctrl+O: type part of a note's name or folder and press Enter to open it,
// as Obsidian's quick switcher does. Without a query it lists the notes
// opened most recently.
Popup {
    id: switcher

    property var vault
    property real textScale: 1
    property color panelColor: "#22221f"
    property color textColor: "#d0d0d0"
    property color mutedColor: "#909191"
    property color highlightColor: "#428bca"
    property string uiFont: "IBM Plex Mono"

    // Enter opens in a new tab, Ctrl+Enter in the current one, and
    // Shift+Enter creates a note named after the query.
    signal noteChosen(string path, bool inCurrentTab)
    signal createRequested(string name)
    signal changeFolderRequested()
    signal turnOffRequested()

    property var results: []

    function scaledSize(pixels) {
        return Math.max(1, Math.round(pixels * textScale));
    }

    function refresh() {
        results = vault.search(queryField.text, 60);
        resultList.currentIndex = results.length > 0 ? 0 : -1;
        resultList.positionViewAtBeginning();
    }

    function choose(index, inCurrentTab) {
        if (index < 0 || index >= results.length)
            return;
        var path = results[index].path;
        close();
        noteChosen(path, inCurrentTab);
    }

    function create() {
        var name = queryField.text.trim();
        if (name.length === 0)
            return;
        close();
        createRequested(name);
    }

    // The matched letters stand out in the accent colour.
    function marked(text, positions) {
        var escape = function(s) {
            return s.replace(/&/g, "&amp;").replace(/</g, "&lt;").replace(/>/g, "&gt;");
        };
        if (!positions || positions.length === 0)
            return escape(text);
        var lookup = {};
        for (var i = 0; i < positions.length; ++i)
            lookup[positions[i]] = true;
        var out = "";
        for (var j = 0; j < text.length; ++j) {
            var c = escape(text[j]);
            out += lookup[j] ? "<font color=\"" + highlightColor + "\"><b>" + c + "</b></font>" : c;
        }
        return out;
    }

    readonly property real headerHeight: scaledSize(44)
    readonly property real rowHeight: scaledSize(50)
    readonly property real footerHeight: scaledSize(28)

    height: Math.min(parent ? parent.height - scaledSize(80) : 600,
                     topPadding + bottomPadding + headerHeight + footerHeight + 14
                     + Math.max(rowHeight, Math.min(resultList.contentHeight, rowHeight * 9)))

    modal: true
    dim: false
    focus: true
    padding: 8
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
    Material.elevation: 8

    onAboutToShow: {
        vault.rescan();
        queryField.text = "";
        refresh();
        queryField.forceActiveFocus();
    }

    background: Rectangle {
        radius: 9
        color: switcher.panelColor
    }

    contentItem: Column {
        spacing: 6

        Item {
            width: parent.width
            height: switcher.headerHeight

            TextInput {
                id: queryField
                objectName: "switcherQuery"
                anchors.left: parent.left
                anchors.right: folderButton.left
                anchors.top: parent.top
                anchors.bottom: parent.bottom
                anchors.leftMargin: 10
                anchors.rightMargin: 10
                verticalAlignment: TextInput.AlignVCenter
                color: switcher.textColor
                selectByMouse: true
                clip: true
                font.family: switcher.uiFont
                font.pixelSize: switcher.scaledSize(17)
                onTextChanged: switcher.refresh()

                Keys.onPressed: function(event) {
                    var enter = event.key === Qt.Key_Return || event.key === Qt.Key_Enter;
                    if (enter && (event.modifiers & Qt.ShiftModifier)) {
                        switcher.create();
                        event.accepted = true;
                    } else if (enter) {
                        switcher.choose(resultList.currentIndex,
                                        (event.modifiers & Qt.ControlModifier) !== 0);
                        event.accepted = true;
                    } else if (event.key === Qt.Key_Down
                               || (event.key === Qt.Key_N && (event.modifiers & Qt.ControlModifier))) {
                        resultList.incrementCurrentIndex();
                        event.accepted = true;
                    } else if (event.key === Qt.Key_Up
                               || (event.key === Qt.Key_P && (event.modifiers & Qt.ControlModifier))) {
                        resultList.decrementCurrentIndex();
                        event.accepted = true;
                    } else if (event.key === Qt.Key_PageDown) {
                        resultList.currentIndex = Math.min(switcher.results.length - 1,
                                                           resultList.currentIndex + 8);
                        event.accepted = true;
                    } else if (event.key === Qt.Key_PageUp) {
                        resultList.currentIndex = Math.max(0, resultList.currentIndex - 8);
                        event.accepted = true;
                    }
                }
            }

            Label {
                anchors.left: queryField.left
                anchors.verticalCenter: parent.verticalCenter
                text: vault.folder.length > 0 ? qsTr("Find a note") : qsTr("Choose a notes folder first")
                visible: queryField.text.length === 0
                color: switcher.mutedColor
                font: queryField.font
            }

            // The vault's name; clicking it picks another folder.
            ItemDelegate {
                id: folderButton
                objectName: "switcherFolderButton"
                anchors.right: offButton.left
                anchors.rightMargin: 4
                anchors.verticalCenter: parent.verticalCenter
                height: switcher.scaledSize(30)
                leftPadding: 10
                rightPadding: 10
                onClicked: {
                    switcher.close();
                    switcher.changeFolderRequested();
                }
                background: Rectangle {
                    radius: 5
                    color: switcher.highlightColor
                    opacity: folderButton.hovered ? 0.16 : 0.08
                }
                contentItem: Label {
                    text: vault.folder.length > 0 ? vault.folderName : qsTr("Choose folder…")
                    color: vault.folder.length > 0 ? switcher.mutedColor : switcher.textColor
                    font.family: switcher.uiFont
                    font.pixelSize: switcher.scaledSize(12)
                    verticalAlignment: Text.AlignVCenter
                }
                ToolTip.visible: hovered && vault.folder.length > 0
                ToolTip.text: qsTr("Change notes folder")
            }

            // Back to plain Omawrite: no folder, no tabs.
            ItemDelegate {
                id: offButton
                objectName: "switcherOffButton"
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                width: height
                height: switcher.scaledSize(30)
                padding: 0
                onClicked: {
                    switcher.close();
                    switcher.turnOffRequested();
                }
                background: Rectangle {
                    radius: 5
                    color: switcher.highlightColor
                    opacity: offButton.hovered ? 0.16 : 0
                }
                contentItem: Label {
                    text: "×"
                    color: switcher.mutedColor
                    horizontalAlignment: Text.AlignHCenter
                    verticalAlignment: Text.AlignVCenter
                    font.family: switcher.uiFont
                    font.pixelSize: switcher.scaledSize(15)
                }
                ToolTip.visible: hovered
                ToolTip.text: qsTr("Stop using a notes folder")
            }
        }

        Rectangle {
            width: parent.width
            height: 1
            color: switcher.mutedColor
            opacity: 0.3
        }

        ListView {
            id: resultList
            objectName: "switcherResults"
            width: parent.width
            height: switcher.availableHeight - switcher.headerHeight - switcher.footerHeight - 14
            clip: true
            model: switcher.results
            boundsBehavior: Flickable.StopAtBounds
            highlightMoveDuration: 0
            ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

            delegate: ItemDelegate {
                id: row
                required property var modelData
                required property int index

                width: resultList.width
                height: switcher.rowHeight
                leftPadding: 10
                rightPadding: 10
                highlighted: ListView.isCurrentItem
                onClicked: switcher.choose(index, false)

                background: Rectangle {
                    radius: 5
                    color: switcher.highlightColor
                    opacity: row.highlighted ? 0.22 : (row.hovered ? 0.12 : 0)
                }

                contentItem: Column {
                    spacing: 2
                    Label {
                        width: parent.width
                        textFormat: Text.StyledText
                        text: switcher.marked(row.modelData.name, row.modelData.nameMatches)
                        elide: Text.ElideRight
                        color: switcher.textColor
                        font.family: switcher.uiFont
                        font.pixelSize: switcher.scaledSize(15)
                    }
                    Label {
                        width: parent.width
                        visible: row.modelData.folder.length > 0
                        textFormat: Text.StyledText
                        text: switcher.marked(row.modelData.folder, row.modelData.folderMatches)
                        elide: Text.ElideMiddle
                        color: switcher.mutedColor
                        font.family: switcher.uiFont
                        font.pixelSize: switcher.scaledSize(11)
                    }
                }
            }

            Label {
                anchors.centerIn: parent
                visible: switcher.results.length === 0
                text: vault.folder.length === 0
                    ? qsTr("No notes folder yet")
                    : (queryField.text.trim().length > 0
                       ? qsTr("No matching notes. Shift+Enter creates “%1”.").arg(queryField.text.trim())
                       : qsTr("No notes in this folder"))
                color: switcher.mutedColor
                font.family: switcher.uiFont
                font.pixelSize: switcher.scaledSize(13)
                width: parent.width - 20
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.Wrap
            }
        }

        Label {
            width: parent.width
            height: switcher.footerHeight
            leftPadding: 10
            verticalAlignment: Text.AlignVCenter
            text: qsTr("↑↓ move   Enter open in new tab   Ctrl+Enter open here   Shift+Enter create   Esc close")
            elide: Text.ElideRight
            color: switcher.mutedColor
            opacity: 0.8
            font.family: switcher.uiFont
            font.pixelSize: switcher.scaledSize(11)
        }
    }
}
