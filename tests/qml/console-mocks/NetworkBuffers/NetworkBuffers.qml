pragma Singleton
import QtQuick 2.9
QtObject {
    property bool busy: false
    property bool needsFix: false
    property string fixDescription: ""
    property string message: "Ready"
    property string problemText: ""
    function apply() {}
    function copyCommand() {}
    function refresh() {}
}
