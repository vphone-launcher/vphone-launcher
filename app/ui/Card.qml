import QtQuick
import QtQuick.Layouts
// A group of rows with lines between them.
Rectangle { id: c; default property alias inside: col.data; Layout.fillWidth: true; implicitHeight: col.implicitHeight + 8; radius: 12; color: Theme.card; border.color: Theme.line
    ColumnLayout { id: col; anchors.left: parent.left; anchors.right: parent.right; anchors.leftMargin: 14; anchors.rightMargin: 12; y: 4; spacing: 0 } }
