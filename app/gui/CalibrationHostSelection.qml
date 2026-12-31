import QtQml 2.2

QtObject {
    property var hosts: []
    property string selectedUuid: ""
    property string testedUuid: ""
    property string preferredUuid: ""
    property bool manuallySelected: false
    readonly property bool hasDefault: currentIndex >= 0 && (hosts.length === 1 || selectedUuid === preferredUuid)
    readonly property int currentIndex: indexOf(selectedUuid)
    readonly property bool testedHostAvailable: indexOf(testedUuid) >= 0
    signal testedHostUnavailable()

    function indexOf(uuid) {
        if (!uuid) return -1
        for (var i = 0; i < hosts.length; ++i) {
            if (hosts[i].uuid === uuid) return i
        }
        return -1
    }

    function reset(preferred) {
        preferredUuid = preferred
        manuallySelected = false
        selectedUuid = ""
        refreshSelection()
    }

    function select(index) {
        if (index < 0 || index >= hosts.length) return
        manuallySelected = true
        selectedUuid = hosts[index].uuid
    }

    function refreshSelection() {
        if (!manuallySelected && !testedUuid && indexOf(preferredUuid) >= 0)
            selectedUuid = preferredUuid
        else if (indexOf(selectedUuid) < 0)
            selectedUuid = hosts.length > 0 ? hosts[0].uuid : ""
    }

    onHostsChanged: refreshSelection()
    onTestedHostAvailableChanged: {
        if (testedUuid && !testedHostAvailable) testedHostUnavailable()
    }
}
