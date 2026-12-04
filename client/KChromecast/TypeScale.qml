pragma Singleton
import QtQuick

QtObject {
    readonly property int body: 12
    readonly property int h1: 21

    function headingPointSize(base) {
        return base * h1 / body
    }
}
