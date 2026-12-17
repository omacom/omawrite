import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Dialog {
    id: root

    property string fileName: "Untitled.md"
    // Backend::printers(): {name, label, isDefault}, the default first.
    property var printers: []
    property bool darkMode: true
    property color pageColor: darkMode ? "#101010" : "#f4f4f4"
    property color textColor: darkMode ? "#d0d0d0" : "#42464c"
    property color strongTextColor: darkMode ? "#eeeeee" : "#222324"
    property color mutedColor: darkMode ? "#909191" : "#8a8d91"
    property color activeButtonColor: "#428bca"
    property color activeButtonLabelColor: "#ffffff"
    property int containerWidth: 480
    property int containerHeight: 360
    property real textScale: 1

    // Saving as a PDF comes after the printers, so it is the choice only
    // when there is no printer.
    readonly property var destinations: printers.concat([{ label: qsTr("Save as PDF"), pdf: true }])
    readonly property bool toPdf: !!destinations[destinationList.currentIndex]?.pdf
    readonly property color wellColor: darkMode ? Qt.rgba(0, 0, 0, 0.22) : Qt.rgba(0, 0, 0, 0.035)
    readonly property color edgeColor: darkMode ? "#424242" : "#c8c8c8"
    // As tall as the buttons, whose text is a little smaller.
    readonly property int rowHeight: Math.max(34, scaled(26))
    // "3", "2-5", or "4-" for the rest; empty is every page. Five digits
    // keep a page number an int.
    readonly property var pagesPattern: /^\s*(?:([1-9]\d{0,4})\s*(?:([-–])\s*([1-9]\d{0,4})?\s*)?)?$/

    // Open or opening: Enter can arrive while the dialog fades in, since
    // finding the printers can hold up Ctrl+P, but nothing answers twice while
    // it fades out.
    readonly property bool live: opened || (!!enter && enter.running)

    // fromPage is 0 for every page, toPage 0 for on to the last.
    signal printRequested(string printer, int copies, int fromPage, int toPage)
    signal pdfRequested(int fromPage, int toPage)

    function scaled(pixels) {
        return Math.round(pixels * textScale);
    }

    function submit() {
        if (!live)
            return;
        const match = pagesPattern.exec(pagesField.text) || [];
        let from = match[1] ? parseInt(match[1]) : 0;
        let to = !match[2] ? from : match[3] ? parseInt(match[3]) : 0;
        if (to > 0 && to < from)
            [from, to] = [to, from];
        close();
        if (toPdf)
            pdfRequested(from, to);
        else
            printRequested(destinations[destinationList.currentIndex].name,
                           Math.max(1, parseInt(copiesField.text) || 1), from, to);
    }

    modal: true
    focus: true
    closePolicy: Popup.CloseOnEscape
    width: Math.min(Math.max(scaled(420), dialogButtons.implicitWidth + 40), containerWidth - 48)
    height: Math.min(implicitHeight, containerHeight - 48)
    x: Math.round((containerWidth - width) / 2)
    y: Math.round((containerHeight - height) / 2)
    padding: 20

    onAboutToShow: {
        destinationList.currentIndex = 0;
        copiesField.text = "1";
        pagesField.text = "";
    }
    onOpened: destinationList.forceActiveFocus()

    // Enter prints from anywhere but Cancel.
    Shortcut {
        sequences: ["Return", "Enter"]
        enabled: root.live && !cancelButton.activeFocus
        onActivated: root.submit()
    }

    Shortcut {
        sequences: ["Alt+" + cancelButton.mnemonic]
        enabled: root.opened && cancelButton.mnemonic !== ""
        onActivated: cancelButton.clicked()
    }

    Overlay.modal: Rectangle {
        color: Qt.rgba(root.pageColor.r, root.pageColor.g, root.pageColor.b, 0.8)
    }

    background: Rectangle {
        color: root.darkMode ? "#1a1a1a" : "#ffffff"
        border.color: root.darkMode ? "#343434" : "#d8d8d8"
        radius: 0
    }

    component Well: Rectangle {
        property bool focused: false
        color: root.wellColor
        border.color: focused ? root.activeButtonColor : root.edgeColor
    }

    component Caption: Text {
        color: root.textColor
        font.family: "IBM Plex Mono"
        font.pixelSize: root.scaled(13)
    }

    // A number typed in a box; it counts as soon as it is typed.
    component Field: TextInput {
        id: field
        property string hint
        property string example
        Layout.preferredHeight: root.rowHeight
        leftPadding: 10
        rightPadding: 10
        verticalAlignment: TextInput.AlignVCenter
        activeFocusOnTab: true
        selectByMouse: true
        clip: true
        color: root.strongTextColor
        selectionColor: root.activeButtonColor
        selectedTextColor: root.activeButtonLabelColor
        font.family: "IBM Plex Mono"
        font.pixelSize: root.scaled(13)
        onActiveFocusChanged: if (activeFocus) selectAll()

        Well {
            z: -1
            anchors.fill: parent
            focused: field.activeFocus
        }
        Caption {
            anchors.left: parent.left
            anchors.leftMargin: field.leftPadding
            anchors.verticalCenter: parent.verticalCenter
            visible: field.text === ""
            text: field.hint
        }
        Caption {
            anchors.right: parent.right
            anchors.rightMargin: field.rightPadding
            anchors.verticalCenter: parent.verticalCenter
            visible: field.text === "" && field.activeFocus
            text: field.example
            color: root.mutedColor
        }
    }

    contentItem: ColumnLayout {
        // Popups sit outside the window's mirrored root, so they mirror here.
        LayoutMirroring.enabled: Qt.application.layoutDirection === Qt.RightToLeft
        LayoutMirroring.childrenInherit: true
        spacing: 16

        Label {
            Layout.fillWidth: true
            text: qsTr("Print %1").arg(root.fileName)
            elide: Text.ElideMiddle
            color: root.strongTextColor
            font.family: "IBM Plex Mono"
            font.pixelSize: root.scaled(16)
            font.bold: true
        }

        // The list gives way, and scrolls, when the window is too short for it.
        Well {
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.preferredHeight: Math.min(destinationList.contentHeight, root.rowHeight * 6) + 8
            Layout.minimumHeight: root.rowHeight + 8
            focused: destinationList.activeFocus

            ListView {
                id: destinationList
                objectName: "destinationList"
                x: 4
                y: 4
                width: parent.width - 8
                height: parent.height - 8
                clip: true
                activeFocusOnTab: true
                boundsBehavior: Flickable.StopAtBounds
                highlightMoveDuration: 0
                model: root.destinations

                delegate: Item {
                    id: row
                    required property var modelData
                    required property int index
                    readonly property bool current: ListView.isCurrentItem
                    // A line between the printers and Save as PDF.
                    readonly property bool parted: !!modelData.pdf && index > 0

                    width: ListView.view.width
                    height: root.rowHeight + (parted ? 9 : 0)

                    Rectangle {
                        visible: row.parted
                        y: 4
                        width: parent.width
                        height: 1
                        color: root.edgeColor
                    }
                    Rectangle {
                        anchors.bottom: parent.bottom
                        width: parent.width
                        height: root.rowHeight
                        color: row.current ? Qt.alpha(root.activeButtonColor, 0.18)
                             : hover.hovered ? Qt.alpha(root.textColor, 0.06) : "transparent"

                        Caption {
                            anchors.left: parent.left
                            anchors.right: badge.left
                            anchors.leftMargin: 10
                            anchors.rightMargin: 10
                            anchors.verticalCenter: parent.verticalCenter
                            text: row.modelData.label
                            elide: Text.ElideRight
                            color: row.current ? root.activeButtonColor : root.textColor
                        }
                        Caption {
                            id: badge
                            anchors.right: parent.right
                            anchors.rightMargin: 10
                            anchors.verticalCenter: parent.verticalCenter
                            text: row.modelData.isDefault ? qsTr("Default") : ""
                            color: root.mutedColor
                            font.pixelSize: root.scaled(11)
                        }
                    }

                    HoverHandler { id: hover }
                    TapHandler {
                        onTapped: destinationList.currentIndex = row.index
                        onDoubleTapped: root.submit()
                    }
                }
            }
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 10

            // A PDF is one copy; there is nothing to repeat it on.
            Caption {
                visible: !root.toPdf
                text: qsTr("Copies")
            }
            Field {
                id: copiesField
                objectName: "copiesField"
                visible: !root.toPdf
                Layout.preferredWidth: root.scaled(56)
                maximumLength: 2
                validator: IntValidator { bottom: 1; top: 99 }
                Keys.onUpPressed: text = Math.min(99, (parseInt(text) || 0) + 1)
                Keys.onDownPressed: text = Math.max(1, (parseInt(text) || 2) - 1)
            }
            Item {
                visible: !root.toPdf
                implicitWidth: 6
            }
            Caption {
                text: qsTr("Pages")
            }
            Field {
                id: pagesField
                objectName: "pagesField"
                Layout.fillWidth: true
                hint: qsTr("All")
                example: "2–5"
                validator: RegularExpressionValidator { regularExpression: root.pagesPattern }
            }
        }
    }

    footer: Item {
        LayoutMirroring.enabled: Qt.application.layoutDirection === Qt.RightToLeft
        LayoutMirroring.childrenInherit: true
        implicitHeight: dialogButtons.implicitHeight + 20

        Row {
            id: dialogButtons
            anchors.right: parent.right
            anchors.rightMargin: 20
            anchors.verticalCenter: parent.verticalCenter
            spacing: 8

            SquareDialogButton {
                id: cancelButton
                objectName: "cancelPrintButton"
                mnemonicLabel: qsTr("&Cancel")
                darkMode: root.darkMode
                textScale: root.textScale
                labelColor: root.textColor
                onClicked: root.reject()
            }

            SquareDialogButton {
                id: printButton
                objectName: "printButton"
                text: root.toPdf ? qsTr("Save…") : qsTr("Print")
                primary: true
                darkMode: root.darkMode
                textScale: root.textScale
                activeColor: root.activeButtonColor
                activeLabelColor: root.activeButtonLabelColor
                onClicked: root.submit()
            }
        }
    }
}
