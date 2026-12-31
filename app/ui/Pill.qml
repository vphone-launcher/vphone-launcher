import QtQuick
// A rounded group of buttons.
Rectangle { id: p; default property alias inside: r.data; implicitWidth: r.implicitWidth + 8; implicitHeight: 40; radius: 20; color: Theme.card; border.color: Theme.line; Row { id: r; anchors.centerIn: parent; spacing: 2 } }
