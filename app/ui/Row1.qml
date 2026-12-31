import QtQuick
import QtQuick.Layouts
// One row of a Card: a word, and what is said or set of it.
Item { id: r; property string text; property string says; property bool last: false; default property alias inside: end.data; Layout.fillWidth: true; implicitHeight: 46
    RowLayout { id: end; anchors.fill: parent; spacing: 10; Words { text: r.text; Layout.fillWidth: !r.says } Words { visible: r.says; text: r.says; color: Theme.dim; horizontalAlignment: Text.AlignRight; elide: Text.ElideMiddle; Layout.fillWidth: true } }
    Rectangle { visible: !r.last; anchors.bottom: parent.bottom; width: parent.width; height: 1; color: Theme.line } }
