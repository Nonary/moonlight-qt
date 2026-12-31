import QtQuick 2.9
import QtQuick.Controls 2.5
import QtQuick.Layouts 1.3
import QtQuick.Window 2.2
import SdlGamepadKeyNavigation 1.0
import "ConsoleStyle.js" as Style

NavigableDialog {
    id: keyboard
    objectName: "consoleKeyboard"
    tabNavigation: false
    signal released()
    Component.onDestruction: released()
    property var targetField: null
    property bool numeric: false
    property var commitHandler: null
    property bool allowText: true
    readonly property bool addressMode: targetField && !!targetField.addressInput
    readonly property bool numberPad: numeric && !allowText && !addressMode
    readonly property bool controllerInput: SdlGamepadKeyNavigation.inputMethod === "controller"
    property bool upperCase: false
    property bool symbols: false
    property bool previousNavMode: false
    property alias draftText: draft.text
    property alias keyGrid: keyGrid
    title: addressMode ? qsTr("Enter PC address") : numeric && targetField && targetField.Accessible.name ?
               targetField.Accessible.name : numeric ? qsTr("Enter a value") : qsTr("Keyboard")
    width: Math.min(Style.px(numeric ? 512 : 936, hostWindow), (Overlay.overlay ? Overlay.overlay.width : 900) - Style.px(32, hostWindow))
    footer: Item { implicitHeight: 0 }
    standardButtons: Dialog.NoButton
    closePolicy: Popup.CloseOnEscape

    function openFor(field, digitsOnly) {
        targetField = field
        numeric = digitsOnly
        allowText = (field.inputMethodHints & Qt.ImhDigitsOnly) === 0
        upperCase = false
        symbols = false
        draft.text = field.text
        draft.cursorPosition = field.cursorPosition === undefined ? draft.length : field.cursorPosition
        previousNavMode = SdlGamepadKeyNavigation.currentUiNavMode()
        open()
    }
    function enterKey(key) {
        draft.insert(draft.cursorPosition, key)
    }
    function commit() {
        if (draft.acceptableInput) accept()
    }
    onOpened: {
        SdlGamepadKeyNavigation.setUiNavMode(false)
        keyGrid.currentIndex = 0
        keyGrid.forceActiveFocus()
    }
    onAccepted: {
        if (targetField) {
            targetField.text = draft.text
            if (typeof targetField.editingFinished === "function") targetField.editingFinished()
            if (commitHandler) commitHandler(draft.text)
        }
    }
    onClosed: {
        SdlGamepadKeyNavigation.setUiNavMode(previousNavMode)
        if (targetField) targetField.forceActiveFocus()
        targetField = null
        commitHandler = null
    }
    Connections {
        target: SdlGamepadKeyNavigation
        enabled: keyboard.opened && keyboard.activeFocus
        function onTriggerPressed(direction) { if (direction > 0) keyboard.commit() }
    }
    contentItem: ColumnLayout {
        spacing: Style.px(12, keyboard.hostWindow)
        Keys.onMenuPressed: keyboard.erase()
        Keys.onHangupPressed: keyboard.commit()
        Keys.onPressed: function(event) {
            if (event.key === Qt.Key_PageUp || event.key === Qt.Key_PageDown) {
                draft.cursorPosition = Math.max(0, Math.min(draft.length, draft.cursorPosition + (event.key === Qt.Key_PageUp ? -1 : 1)))
                event.accepted = true
            }
        }
        TextField {
            id: draft
            objectName: "keyboardDraft"
            Layout.fillWidth: true
            font.family: "Inter"
            Layout.preferredHeight: Style.px(54, keyboard.hostWindow)
            leftPadding: Style.px(16, keyboard.hostWindow)
            rightPadding: leftPadding
            horizontalAlignment: keyboard.numberPad ? TextInput.AlignRight : TextInput.AlignLeft
            verticalAlignment: TextInput.AlignVCenter
            color: Style.text
            background: Rectangle {
                radius: Style.px(6, keyboard.hostWindow)
                color: Style.background
                border.color: draft.activeFocus ? Style.text : Style.outline
            }
            font.pixelSize: Style.typeSize("heading", keyboard.hostWindow)
            selectByMouse: true
            cursorVisible: keyboard.opened
            selectionColor: Style.text
            selectedTextColor: Style.surface
            maximumLength: keyboard.targetField ? keyboard.targetField.maximumLength : 32767
            validator: keyboard.targetField ? keyboard.targetField.validator : null
            Keys.onDownPressed: keyGrid.forceActiveFocus()
            Keys.onReturnPressed: keyboard.commit()
            Keys.onEnterPressed: keyboard.commit()
        }
        GridView {
            id: keyGrid
            objectName: "keyboardKeys"
            Layout.fillWidth: true
            Layout.preferredHeight: cellHeight * Math.ceil(count / columns)
            property int columns: keyboard.numeric ? 3 : 10
            cellWidth: width / columns
            cellHeight: Style.px(56, keyboard.hostWindow)
            interactive: false
            property var rowLengths: keyboard.numeric ? [3,3,3,3] : keyboard.symbols ? [10,10,10,10,2] : [10,9,7]
            model: keyboard.numeric ? "123456789".split("").concat(keyboard.numberPad ? ["erase", "0", "finish"] :
                                                               [".", "0", keyboard.addressMode ? ":" : ","]) : keyboard.symbols ?
                "1234567890!@#$%^&*()_-+=[]{}:/\\.,?;\"'<>|~`".split("") :
                (keyboard.upperCase ? "QWERTYUIOPASDFGHJKL ZXCVBNM   " : "qwertyuiopasdfghjkl zxcvbnm   ").split("")
            function activate(index) {
                var key = model[index]
                if (key === "finish") keyboard.commit()
                else if (key === "erase") keyboard.erase()
                else if (key && key !== " ") keyboard.enterKey(key)
            }
            function move(dx, dy) {
                var row = Math.floor(currentIndex / columns), col = currentIndex % columns
                if (dy && row + dy >= rowLengths.length) { (keyboard.numberPad ? cancelButton : backspace).forceActiveFocus(); return }
                if (dy && row + dy < 0) { draft.forceActiveFocus(); return }
                row += dy
                col = Math.max(0, Math.min(rowLengths[row] - 1, col + dx))
                currentIndex = Math.min(count - 1, row * columns + col)
            }
            delegate: ConsoleButton {
                id: keyButton
                readonly property bool current: GridView.isCurrentItem && keyGrid.activeFocus
                width: keyGrid.cellWidth - Style.px(8, keyboard.hostWindow)
                height: keyGrid.cellHeight - Style.px(8, keyboard.hostWindow)
                text: modelData === "erase" ? keyboard.actionText("options", "⌫") : modelData === "finish" ? keyboard.actionText("done", qsTr("Done")) : modelData
                Accessible.name: modelData === "erase" ? qsTr("Backspace") : text
                leftPadding: 0
                rightPadding: 0
                background: Rectangle {
                    radius: Style.px(5, keyboard.hostWindow)
                    color: keyButton.current ? Style.text : keyButton.down || keyButton.hovered ? Qt.lighter(Style.control, 1.4) : Style.control
                }
                contentItem: ConsoleText {
                    text: keyButton.text
                    font: keyButton.font
                    color: !keyButton.enabled ? Style.disabled : keyButton.current ? Style.background : Style.text
                    horizontalAlignment: Text.AlignHCenter
                    verticalAlignment: Text.AlignVCenter
                }
                activeFocusOnTab: false
                onActiveFocusChanged: if (activeFocus) keyGrid.currentIndex = index
                focus: GridView.isCurrentItem
                visible: modelData !== " "
                enabled: visible && (modelData !== "finish" || draft.acceptableInput)
                font.pixelSize: Style.typeSize(modelData === "finish" ? "secondary" : "heading", keyboard.hostWindow)
                Keys.onLeftPressed: keyGrid.move(-1,0)
                Keys.onRightPressed: keyGrid.move(1,0)
                Keys.onUpPressed: keyGrid.move(0,-1)
                Keys.onDownPressed: keyGrid.move(0,1)
                onClicked: { keyGrid.currentIndex = index; keyGrid.activate(index); if (keyboard.visible) keyGrid.forceActiveFocus() }
            }
            Keys.onReturnPressed: activate(currentIndex)
            Keys.onEnterPressed: activate(currentIndex)
            Keys.onSpacePressed: activate(currentIndex)
            Keys.onLeftPressed: move(-1,0)
            Keys.onRightPressed: move(1,0)
            Keys.onDownPressed: move(0,1)
            Keys.onUpPressed: move(0,-1)
        }
        RowLayout {
            spacing: Style.px(12, keyboard.hostWindow)
            Layout.fillWidth: true
            visible: !keyboard.numberPad
            ConsoleButton { text: keyboard.numeric || keyboard.symbols ? qsTr("ABC") : qsTr("123 / #"); visible: keyboard.allowText; onClicked: { if (keyboard.numeric) keyboard.numeric = false; else keyboard.symbols = !keyboard.symbols; keyGrid.currentIndex = 0 } }
            ConsoleButton { text: qsTr("Shift"); selected: keyboard.upperCase; visible: !keyboard.numeric && !keyboard.symbols; onClicked: keyboard.upperCase = !keyboard.upperCase }
            ConsoleButton { text: qsTr("Space"); visible: !keyboard.numeric; Layout.fillWidth: true; onClicked: keyboard.enterKey(" ") }
            ConsoleButton {
                id: backspace
                text: keyboard.actionText("options", qsTr("Backspace"))
                onClicked: keyboard.erase()
            }
            Keys.onUpPressed: keyGrid.forceActiveFocus()
            Keys.onDownPressed: (doneButton.enabled ? doneButton : cancelButton).forceActiveFocus()
            Keys.onLeftPressed: keyboard.focusPrevious()
            Keys.onRightPressed: keyboard.focusNext()
        }
        RowLayout {
            spacing: Style.px(12, keyboard.hostWindow)
            ConsoleText {
                role: "caption"
                text: keyboard.actionText("sections", qsTr("Cursor"))
                visible: keyboard.controllerInput
            }
            Item { Layout.fillWidth: true }
            ConsoleButton { id: cancelButton; text: keyboard.actionText("back", qsTr("Cancel")); onClicked: keyboard.reject() }
            ConsoleButton {
                id: doneButton
                text: keyboard.actionText("done", qsTr("Done"))
                visible: !keyboard.numberPad
                enabled: draft.acceptableInput
                primary: true
                onClicked: keyboard.commit()
            }
            Layout.fillWidth: true
            Keys.onUpPressed: (keyboard.numberPad ? keyGrid : backspace).forceActiveFocus()
            Keys.onLeftPressed: keyboard.focusPrevious()
            Keys.onRightPressed: keyboard.focusNext()
        }
    }
    function actionText(action, label) {
        return controllerInput ? commandLabel(action) + "  " + label : label
    }
    function commandLabel(action) {
        return hostWindow && typeof hostWindow.controllerLabel === "function" ? hostWindow.controllerLabel(action) : action === "options" ? "X" : action === "done" ? "RT" : action === "back" ? "B" : "LB / RB"
    }
    function erase() { if (draft.cursorPosition > 0) draft.remove(draft.cursorPosition - 1, draft.cursorPosition) }
    function focusNext() { var item = keyGrid.Window.activeFocusItem; if (item) { var next = item.nextItemInFocusChain(true); if (next.parent === item.parent) next.forceActiveFocus() } }
    function focusPrevious() { var item = keyGrid.Window.activeFocusItem; if (item) { var next = item.nextItemInFocusChain(false); if (next.parent === item.parent) next.forceActiveFocus() } }
}
