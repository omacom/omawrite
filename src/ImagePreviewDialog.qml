import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Dialog {
    id: root
    objectName: "imagePreviewDialog"

    property url imageUrl
    property string altText: ""
    property string displayPath: ""
    property bool darkMode: true
    property color pageColor: darkMode ? "#101010" : "#f4f4f4"
    property color textColor: darkMode ? "#d0d0d0" : "#42464c"
    property color strongTextColor: darkMode ? "#eeeeee" : "#222324"
    property color activeButtonColor: "#428bca"
    property color activeButtonLabelColor: "#ffffff"
    property real textScale: 1
    property int containerWidth: 1280
    property int containerHeight: 820

    readonly property bool loadFailed: previewImage.status === Image.Error
    readonly property int maxDialogWidth: Math.max(0, Math.min(Math.round(containerWidth * 0.85), containerWidth - 48))
    readonly property int maxDialogHeight: Math.max(0, Math.min(Math.round(containerHeight * 0.85), containerHeight - 48))
    readonly property int minDialogWidth: Math.min(Math.round(360 * textScale), maxDialogWidth)
    readonly property real naturalWidth: loadFailed ? Math.max(1, minDialogWidth - 48)
        : (previewImage.implicitWidth > 0 ? previewImage.implicitWidth : Math.round(480 * textScale))
    readonly property real naturalHeight: previewImage.implicitHeight > 0 ? previewImage.implicitHeight : Math.round(320 * textScale)
    readonly property real availableImageWidth: Math.max(1, maxDialogWidth - 48)
    readonly property real availableImageHeight: Math.max(1, maxDialogHeight - Math.round(160 * textScale))
    readonly property real imageFitScale: Math.min(1, availableImageWidth / naturalWidth, availableImageHeight / naturalHeight)

    title: altText.length > 0 ? altText : displayPath
    modal: true
    focus: true
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
    implicitWidth: Math.max(minDialogWidth, Math.round(naturalWidth * imageFitScale) + 48)
    implicitHeight: header.implicitHeight + footer.implicitHeight
                    + topPadding + bottomPadding
                    + (loadFailed
                       ? Math.max(Math.round(72 * textScale), previewErrorLabel.implicitHeight + 24)
                       : Math.max(1, Math.round(naturalHeight * imageFitScale)))
    width: Math.max(0, Math.min(implicitWidth, maxDialogWidth))
    height: Math.max(0, Math.min(implicitHeight, maxDialogHeight))
    x: Math.round((containerWidth - width) / 2)
    y: Math.round((containerHeight - height) / 2)
    padding: 24

    onOpened: closeButton.forceActiveFocus()

    Shortcut {
        sequence: "Ctrl+Shift+I"
        enabled: root.opened
        onActivated: root.close()
    }

    Overlay.modal: Rectangle {
        color: Qt.rgba(root.pageColor.r, root.pageColor.g, root.pageColor.b, 0.8)
    }

    background: Rectangle {
        color: root.darkMode ? "#181818" : "#fbfbfb"
        border.color: root.darkMode ? "#343434" : "#d8d8d8"
        border.width: 1
        radius: 0
    }

    header: ColumnLayout {
        // Popups sit outside the window's mirrored root, so they mirror here.
        LayoutMirroring.enabled: Qt.application.layoutDirection === Qt.RightToLeft
        LayoutMirroring.childrenInherit: true
        spacing: 4

        Label {
            objectName: "previewAltLabel"
            visible: root.altText.length > 0
            Layout.fillWidth: true
            Layout.leftMargin: 24
            Layout.rightMargin: 24
            Layout.topMargin: 20
            text: root.altText
            textFormat: Text.PlainText
            color: root.strongTextColor
            font.family: "IBM Plex Mono"
            font.pixelSize: Math.round(14 * root.textScale)
            font.bold: true
            wrapMode: Text.Wrap
        }

        Label {
            objectName: "previewPathLabel"
            visible: root.displayPath.length > 0
            Layout.fillWidth: true
            Layout.leftMargin: 24
            Layout.rightMargin: 24
            Layout.topMargin: root.altText.length > 0 ? 0 : 20
            Layout.bottomMargin: 4
            text: root.displayPath
            textFormat: Text.PlainText
            color: root.textColor
            font.family: "IBM Plex Mono"
            font.pixelSize: Math.round(12 * root.textScale)
            elide: Text.ElideMiddle
        }
    }

    contentItem: Item {
        LayoutMirroring.enabled: Qt.application.layoutDirection === Qt.RightToLeft
        LayoutMirroring.childrenInherit: true
        clip: true

        Image {
            id: previewImage
            objectName: "previewImage"
            visible: !root.loadFailed
            anchors.centerIn: parent
            width: Math.min(parent.width, implicitWidth > 0 ? implicitWidth : parent.width)
            height: Math.min(parent.height, implicitHeight > 0 ? implicitHeight : parent.height)
            fillMode: Image.PreserveAspectFit
            autoTransform: true
            asynchronous: false
            cache: false
            source: root.imageUrl
        }

        Label {
            id: previewErrorLabel
            objectName: "previewErrorLabel"
            visible: root.loadFailed
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.verticalCenter: parent.verticalCenter
            horizontalAlignment: Text.AlignHCenter
            text: qsTr("Could not read image: %1").arg(root.displayPath)
            textFormat: Text.PlainText
            color: root.textColor
            font.family: "IBM Plex Mono"
            font.pixelSize: Math.round(13 * root.textScale)
            wrapMode: Text.Wrap
        }
    }

    footer: Item {
        LayoutMirroring.enabled: Qt.application.layoutDirection === Qt.RightToLeft
        LayoutMirroring.childrenInherit: true
        implicitHeight: closeButton.implicitHeight + 20

        SquareDialogButton {
            id: closeButton
            anchors.right: parent.right
            anchors.rightMargin: 24
            anchors.verticalCenter: parent.verticalCenter
            text: qsTr("Close")
            primary: true
            darkMode: root.darkMode
            textScale: root.textScale
            activeColor: root.activeButtonColor
            activeLabelColor: root.activeButtonLabelColor
            onClicked: root.close()
        }
    }
}
