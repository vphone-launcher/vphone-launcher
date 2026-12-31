import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
// A question over the window.
Popup {
    id: s; property string title; default property alias inside: col.data; parent: Overlay.overlay; anchors.centerIn: parent; width: 460; padding: 24; modal: true; focus: true
    Overlay.modal: Rectangle { color: "#99000000"; Behavior on opacity { NumberAnimation { duration: Theme.slow } } }
    enter: Transition { ParallelAnimation { NumberAnimation { property: "opacity"; from: 0; to: 1; duration: Theme.quick } NumberAnimation { property: "scale"; from: 0.95; to: 1; duration: Theme.slow; easing.type: Easing.OutCubic } } }
    exit: Transition { ParallelAnimation { NumberAnimation { property: "opacity"; to: 0; duration: Theme.quick } NumberAnimation { property: "scale"; to: 0.97; duration: Theme.quick } } }
    background: Rectangle { radius: 14; color: Theme.card; border.color: Theme.line }
    contentItem: ColumnLayout { id: col; spacing: 8; Headline { text: s.title; font.pixelSize: 21; Layout.fillWidth: true; Layout.bottomMargin: 8 } }
}
