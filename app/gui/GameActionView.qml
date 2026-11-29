import QtQuick 2.0
import QtQuick.Controls 2.2
import QtQuick.Window 2.2
import StreamingPreferences 1.0
import "ConsoleStyle.js" as Style

Item {
    id: view
    objectName: "gameActionView"
    property string appName
    property url artwork
    property string warningText
    property string status
    property string compactStatus
    property string disconnectHint
    property bool showSpinner
    readonly property bool largeLayout: window.largeGameActionLayout

    // The same entrance follows the game through start, resume and quit.
    NumberAnimation {
        id: entrance
        target: view; property: "scale"; from: 0.94; to: 1
        duration: 180; easing.type: Easing.OutCubic
    }
    onVisibleChanged: if (visible && !StreamingPreferences.uiReducedMotion) entrance.restart()
    Component.onCompleted: if (visible && !StreamingPreferences.uiReducedMotion) entrance.restart()

    Loader {
        anchors.fill: parent
        active: view.largeLayout && view.visible
        sourceComponent: FullscreenLaunchView {
            title: view.appName
            warningText: view.warningText
            artwork: view.artwork
            status: view.status
            disconnectHint: view.disconnectHint
            showSpinner: view.showSpinner
        }
    }

    Item {
        objectName: "compactLaunchView"
        anchors.fill: parent
        visible: !view.largeLayout

        Column {
            anchors.centerIn: parent; width: parent.width * 0.75
            Image { anchors.horizontalCenter: parent.horizontalCenter; source: view.artwork; width: Style.px(130, Window.window); height: Style.px(175, Window.window); fillMode: Image.PreserveAspectFit }
            Label { text: view.appName; width: parent.width; horizontalAlignment: Text.AlignHCenter; font.pixelSize: Style.typeSize("title", Window.window); wrapMode: Text.Wrap }
        }
        Row {
            anchors.horizontalCenter: parent.horizontalCenter; y: parent.height * 0.70
            spacing: 5

            BusyIndicator {
                id: stageSpinner
                running: visible
                visible: view.showSpinner
            }

            Label {
                height: stageSpinner.height
                text: view.compactStatus
                font.pixelSize: Style.typeSize("body", Window.window)
                verticalAlignment: Text.AlignVCenter

                wrapMode: Text.Wrap
            }
        }

        Label {
            anchors.bottom: parent.bottom
            anchors.bottomMargin: Style.px(48, Window.window)
            anchors.horizontalCenter: parent.horizontalCenter
            width: parent.width * 0.85
            horizontalAlignment: Text.AlignHCenter
            font.pixelSize: Style.typeSize("body", Window.window)
            verticalAlignment: Text.AlignVCenter
            text: view.disconnectHint

            wrapMode: Text.Wrap
        }
    }
}
