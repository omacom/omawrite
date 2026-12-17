import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

Dialog {
    id: root

    property string fileName: "Untitled.md"
    property var printers: []
    property bool darkMode: true
    property color pageColor: darkMode ? "#101010" : "#f4f4f4"
    property color textColor: darkMode ? "#d0d0d0" : "#42464c"
    property color strongTextColor: darkMode ? "#eeeeee" : "#222324"
    property color activeButtonColor: "#428bca"
    property color activeButtonLabelColor: "#ffffff"
    property int containerWidth: 480
    property int containerHeight: 360
    property real textScale: 1

    // fromPage is 0 for every page.
    signal printRequested(string printer, int copies, int fromPage, int toPage)

    function submit() {
        if (!printButton.enabled)
            return;
        close();
        printRequested(printerBox.currentText, copiesBox.value,
                       rangeButton.checked ? fromBox.value : 0, toBox.value);
    }

    modal: true
    focus: true
    closePolicy: Popup.CloseOnEscape
    width: Math.min(Math.max(480, implicitWidth, dialogButtons.implicitWidth + 40), containerWidth - 48)
    x: Math.round((containerWidth - width) / 2)
    y: Math.round((containerHeight - height) / 2)
    padding: 20

    onAboutToShow: {
        printerBox.currentIndex = 0;
        copiesBox.value = 1;
        allButton.checked = true;
        fromBox.value = 1;
        toBox.value = 1;
    }
    onOpened: (printButton.enabled ? printButton : cancelButton).forceActiveFocus()

    // Enter prints from anywhere but Cancel and the open printer list.
    Shortcut {
        sequences: ["Return", "Enter"]
        enabled: root.opened && !cancelButton.activeFocus && !printerBox.popup.visible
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

    component FieldLabel: Label {
        color: root.textColor
        font.family: "IBM Plex Mono"
        font.pixelSize: Math.round(13 * root.textScale)
    }

    component NumberBox: SpinBox {
        editable: true
        // A number still being typed counts when Enter prints.
        live: true
        to: 9999
        font.family: "IBM Plex Mono"
        font.pixelSize: Math.round(13 * root.textScale)
        Material.roundedScale: Material.NotRounded
    }

    contentItem: ColumnLayout {
        // Popups sit outside the window's mirrored root, so they mirror here.
        LayoutMirroring.enabled: Qt.application.layoutDirection === Qt.RightToLeft
        LayoutMirroring.childrenInherit: true
        spacing: 12

        Label {
            Layout.fillWidth: true
            text: qsTr("Print %1").arg(root.fileName)
            elide: Text.ElideMiddle
            color: root.strongTextColor
            font.family: "IBM Plex Mono"
            font.pixelSize: Math.round(16 * root.textScale)
            font.bold: true
        }

        GridLayout {
            Layout.fillWidth: true
            columns: 2
            columnSpacing: 16
            rowSpacing: 8

            FieldLabel { text: qsTr("Printer") }
            ComboBox {
                id: printerBox
                objectName: "printerBox"
                Layout.fillWidth: true
                model: root.printers
                displayText: count > 0 ? currentText : qsTr("No printers")
                font.family: "IBM Plex Mono"
                font.pixelSize: Math.round(13 * root.textScale)
                Material.roundedScale: Material.NotRounded
            }

            FieldLabel { text: qsTr("Copies") }
            NumberBox {
                id: copiesBox
                objectName: "copiesBox"
                from: 1
                to: 99
            }

            FieldLabel { text: qsTr("Pages") }
            RowLayout {
                spacing: 4

                RadioButton {
                    id: allButton
                    objectName: "allPagesButton"
                    text: qsTr("All")
                    font.family: "IBM Plex Mono"
                    font.pixelSize: Math.round(13 * root.textScale)
                }
                RadioButton {
                    id: rangeButton
                    objectName: "pageRangeButton"
                    Accessible.name: fromBox.value + "–" + toBox.value
                }
                NumberBox {
                    id: fromBox
                    objectName: "fromPageBox"
                    from: 1
                    enabled: rangeButton.checked
                }
                FieldLabel { text: "–" }
                NumberBox {
                    id: toBox
                    objectName: "toPageBox"
                    from: fromBox.value
                    enabled: rangeButton.checked
                }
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
                text: qsTr("Print")
                enabled: printerBox.count > 0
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
