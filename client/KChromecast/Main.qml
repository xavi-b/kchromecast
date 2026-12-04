import QtQuick
import QtQuick.Controls
import KChromecast

ApplicationWindow {
    id: window
    width: 880
    height: 640
    minimumWidth: 520
    minimumHeight: 560
    visible: true
    title: CasterController.casting
           ? qsTr("Casting — %1").arg(CasterController.deviceName)
           : qsTr("KChromecast")

    Shortcut {
        sequences: [StandardKey.Cancel]
        enabled: CasterController.casting
        onActivated: CasterController.stopCast()
    }

    CastPage {
        anchors.fill: parent
        anchors.margins: 20
    }
}
