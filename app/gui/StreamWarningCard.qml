import QtQuick 2.9
import "ConsoleStyle.js" as Style

Rectangle {
    id: card
    objectName: "launchWarningBanner"
    property string message
    property real uiScale: 1

    readonly property int inset: Math.round(18 * uiScale)
    visible: message.length > 0
    height: visible ? Math.max(badge.height, copy.implicitHeight) + 2 * inset : 0
    radius: Math.round(16 * uiScale)
    color: "#1E1B16"
    border.color: "#63502E"
    border.width: 1

    Rectangle {
        id: badge
        anchors.left: parent.left
        anchors.leftMargin: card.inset
        anchors.top: parent.top
        anchors.topMargin: card.inset
        width: Math.round(32 * card.uiScale)
        height: width
        radius: width / 2
        color: "#493519"
        Text {
            anchors.centerIn: parent
            text: "!"
            color: Style.warning
            font.pixelSize: Math.round(22 * card.uiScale)
            font.bold: true
            Accessible.ignored: true
        }
    }

    Text {
        id: copy
        objectName: "launchWarningText"
        anchors.left: badge.right
        anchors.right: parent.right
        anchors.leftMargin: Math.round(14 * card.uiScale)
        anchors.rightMargin: card.inset
        anchors.verticalCenter: parent.verticalCenter
        text: card.message
        textFormat: Text.PlainText
        color: "#FFF1D3"
        font.pixelSize: Math.round(24 * card.uiScale)
        font.weight: Font.DemiBold
        wrapMode: Text.Wrap
        Accessible.role: Accessible.AlertMessage
        Accessible.name: text
    }
}
