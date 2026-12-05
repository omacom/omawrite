import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material

Popup {
    id: picker

    property var lengths: []
    property int currentLength: 65
    // The first choice is the default, matching Backend::defaultEditorColumns.
    readonly property int defaultLength: lengthModel.length > 0 ? lengthModel[0] : 65
    property real textScale: 1
    property color panelColor: "#22221f"
    property color textColor: "#d0d0d0"
    property color mutedColor: "#909191"
    property color highlightColor: "#428bca"

    signal lengthChosen(int columns)

    function scaledSize(pixels) {
        return Math.max(1, Math.round(pixels * textScale));
    }

    function indexOfLength(columns) {
        for (var i = 0; i < lengthModel.length; ++i) {
            if (lengthModel[i] === columns)
                return i;
        }
        return -1;
    }

    // Choices arrive as decimal strings, the same way the font list does.
    readonly property var lengthModel: {
        var values = [];
        var count = lengths ? lengths.length : 0;
        for (var i = 0; i < count; ++i)
            values.push(Number(lengths[i]));
        return values;
    }

    function choose(columns) {
        lengthChosen(columns);
        close();
    }

    function chooseCurrent() {
        if (lengthColumn.currentIndex < 0 || lengthColumn.currentIndex >= lengthModel.length)
            return;
        choose(lengthModel[lengthColumn.currentIndex]);
    }

    readonly property int rowHeight: scaledSize(36)
    // The font picker uses the same cap. Four rows fit at the in-app limit;
    // the cap matters when the desktop text size is raised on top of that.
    property real maximumHeight: 440
    height: Math.min(maximumHeight,
                     topPadding + bottomPadding + rowHeight * Math.max(1, lengthModel.length))

    FontMetrics {
        id: numberMetrics
        font.family: "IBM Plex Mono"
        font.pixelSize: picker.scaledSize(16)
    }
    FontMetrics {
        id: badgeMetrics
        font.family: "IBM Plex Mono"
        font.pixelSize: picker.scaledSize(11)
    }

    // Row padding and the gap before the badge are 8. The width follows the
    // active translation, so "Default" fits beside the number in every language.
    readonly property real rowWidth: {
        var numberWidth = 0
        for (var i = 0; i < lengthModel.length; ++i) {
            var label = lengthModel[i] === 0 ? "↔" : String(lengthModel[i])
            numberWidth = Math.max(numberWidth, numberMetrics.advanceWidth(label))
        }
        return Math.ceil(padding * 2 + 24 + numberWidth
                         + badgeMetrics.advanceWidth("✓ " + qsTr("Default")))
    }
    width: rowWidth

    modal: false
    focus: true
    padding: 8
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutsideParent
    Material.elevation: 8

    onAboutToShow: lengthColumn.currentIndex = Math.max(0, indexOfLength(currentLength))
    onOpened: {
        lengthColumn.forceActiveFocus()
        Qt.callLater(lengthFlick.showCurrentRow)
    }

    background: Rectangle {
        radius: 9
        color: picker.panelColor
    }

    contentItem: Flickable {
        id: lengthFlick
        contentHeight: lengthColumn.height
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

        function showCurrentRow() {
            var y = lengthColumn.currentIndex * picker.rowHeight
            if (y < contentY)
                contentY = y
            else if (y + picker.rowHeight > contentY + height)
                contentY = y + picker.rowHeight - height
        }

        Column {
            id: lengthColumn
            width: lengthFlick.width
            focus: true
            property int currentIndex: 0

            function move(step) {
                var count = picker.lengthModel.length;
                if (count === 0)
                    return;
                currentIndex = (currentIndex + step + count) % count;
                lengthFlick.showCurrentRow()
            }

            Keys.onUpPressed: function(event) {
                move(-1);
                event.accepted = true;
            }
            Keys.onDownPressed: function(event) {
                move(1);
                event.accepted = true;
            }
            Keys.onReturnPressed: picker.chooseCurrent()
            Keys.onEnterPressed: picker.chooseCurrent()

            Repeater {
                model: picker.lengthModel

                delegate: ItemDelegate {
                    id: row
                    required property var modelData
                    required property int index

                    objectName: "lineLengthOption" + modelData
                    width: lengthColumn.width
                    height: picker.rowHeight
                    leftPadding: 8
                    rightPadding: 8
                    highlighted: index === lengthColumn.currentIndex
                    onClicked: picker.choose(modelData)

                    background: Rectangle {
                        radius: 5
                        color: picker.highlightColor
                        opacity: row.highlighted ? 0.22 : (row.hovered ? 0.12 : 0)
                    }

                    contentItem: Item {
                        Label {
                            anchors.left: parent.left
                            anchors.right: badge.left
                            anchors.rightMargin: 8
                            anchors.verticalCenter: parent.verticalCenter
                            text: row.modelData === 0 ? "↔" : row.modelData
                            color: picker.textColor
                            font.family: "IBM Plex Mono"
                            font.pixelSize: picker.scaledSize(16)
                        }

                        Label {
                            id: badge
                            anchors.right: parent.right
                            anchors.verticalCenter: parent.verticalCenter
                            text: [row.modelData === picker.currentLength ? "✓" : "",
                                   row.modelData === picker.defaultLength ? qsTr("Default") : ""]
                                  .filter(function(part) { return part.length > 0; }).join(" ")
                            color: picker.mutedColor
                            font.family: "IBM Plex Mono"
                            font.pixelSize: picker.scaledSize(11)
                        }
                    }
                }
            }
        }
    }
}
