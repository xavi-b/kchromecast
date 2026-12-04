import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtMultimedia
import QtQml
import KChromecast

ColumnLayout {
    spacing: 12

    Label {
        text: qsTr("Cast a screen")
        font.pointSize: TypeScale.headingPointSize(Qt.application.font.pointSize > 0 ? Qt.application.font.pointSize : TypeScale.body)
        font.weight: Font.Medium
        wrapMode: Text.WordWrap
        Layout.fillWidth: true
        Accessible.role: Accessible.Heading
    }

    Label {
        text: qsTr("Open KChromecast on the Android TV, then share a screen when Plasma asks. Sound playing on this computer is sent with the picture.")
        wrapMode: Text.WordWrap
        Layout.fillWidth: true
    }

    RowLayout {
        spacing: 20
        Layout.fillWidth: true
        Layout.fillHeight: true

        ColumnLayout {
            spacing: 8
            Layout.fillWidth: true
            Layout.fillHeight: true

            Label {
                text: qsTr("Android TV")
                font.weight: Font.Medium
                Layout.fillWidth: true
            }

            Label {
                text: qsTr("Address")
                Layout.fillWidth: true
            }

            TextField {
                text: CasterController.host
                enabled: !CasterController.casting
                selectByMouse: true
                inputMethodHints: Qt.ImhNoAutoUppercase | Qt.ImhNoPredictiveText
                placeholderText: qsTr("192.168.1.78")
                Layout.fillWidth: true
                Accessible.name: qsTr("TV address")
                onTextEdited: CasterController.host = text
            }

            Label {
                text: qsTr("Port")
                Layout.fillWidth: true
                Layout.topMargin: 8
            }

            TextField {
                id: portField
                text: CasterController.port
                enabled: !CasterController.casting
                selectByMouse: true
                inputMethodHints: Qt.ImhDigitsOnly
                validator: IntValidator {
                    bottom: 1
                    top: 65535
                }
                Layout.fillWidth: true
                Accessible.name: qsTr("TV port")
                onEditingFinished: {
                    const value = parseInt(text)
                    if (value >= 1 && value <= 65535)
                        CasterController.port = value
                    text = CasterController.port
                }
            }

            Item {
                Layout.fillHeight: true
            }
        }

        ColumnLayout {
            spacing: 8
            Layout.preferredWidth: 300
            Layout.fillHeight: true

            Rectangle {
                color: palette.alternateBase
                Layout.fillWidth: true
                Layout.preferredHeight: 180
                Accessible.name: qsTr("Preview of the shared screen")
                Accessible.role: Accessible.Graphic

                VideoOutput {
                    id: preview
                    anchors.fill: parent
                    fillMode: VideoOutput.PreserveAspectFit
                    visible: CasterController.casting
                }

                Label {
                    anchors.centerIn: parent
                    text: qsTr("Preview")
                    color: palette.placeholderText
                    visible: !CasterController.casting
                }
            }

            Label {
                text: qsTr("Connected outputs")
                font.weight: Font.Medium
                Layout.fillWidth: true
                Layout.topMargin: 8
            }

            Repeater {
                model: CasterController.screenLabels

                Label {
                    required property string modelData
                    text: modelData
                    wrapMode: Text.WordWrap
                    Layout.fillWidth: true
                }
            }

            Item {
                Layout.fillHeight: true
            }

            Label {
                text: qsTr("Picture")
                font.weight: Font.Medium
                Layout.fillWidth: true
            }

            ComboBox {
                model: CasterController.qualityLabels
                currentIndex: CasterController.qualityIndex
                enabled: !CasterController.casting
                Layout.fillWidth: true
                onActivated: CasterController.qualityIndex = currentIndex
                Accessible.name: qsTr("Picture quality")
            }

            Button {
                text: CasterController.casting ? qsTr("Stop casting") : qsTr("Cast screen")
                highlighted: true
                enabled: CasterController.casting || CasterController.canCast
                Layout.fillWidth: true
                onClicked: CasterController.casting ? CasterController.stopCast() : CasterController.startCast()
            }
        }
    }

    RowLayout {
        spacing: 8
        Layout.fillWidth: true

        BusyIndicator {
            running: CasterController.busy
            visible: running
            Layout.preferredWidth: 22
            Layout.preferredHeight: 22
        }

        Label {
            text: CasterController.status
            wrapMode: Text.WordWrap
            Layout.fillWidth: true
            Accessible.role: Accessible.StatusBar
        }
    }

    Binding {
        target: CasterController
        property: "previewSink"
        value: preview.videoSink
        when: preview.videoSink !== null
    }
}
