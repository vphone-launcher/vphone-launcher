import QtQuick
import QtQuick.Controls.Basic
// A menu out of {text, go, bad}.
Menu {
    id: m; property var items: []; padding: 5; width: 210; transformOrigin: Item.Top
    enter: Transition { ParallelAnimation { NumberAnimation { property: "opacity"; from: 0; to: 1; duration: Theme.quick } NumberAnimation { property: "scale"; from: 0.94; to: 1; duration: Theme.quick; easing.type: Easing.OutCubic } } } exit: Transition { NumberAnimation { property: "opacity"; to: 0; duration: Theme.quick } }
    background: Rectangle { radius: 10; color: Theme.card; border.color: Theme.line }
    Instantiator { model: m.items; onObjectAdded: (i, o) => m.insertItem(i, o); onObjectRemoved: (i, o) => m.removeItem(o)
        delegate: MenuItem { id: it; required property var modelData; text: modelData.text; enabled: !modelData.off; implicitHeight: 34; onTriggered: modelData.go(); contentItem: Row { spacing: 10; leftPadding: 6; opacity: it.enabled ? 1 : 0.4; Icon { visible: !!it.modelData.glyph; name: it.modelData.glyph || ""; size: 16; color: it.modelData.bad ? Theme.bad : Theme.dim; anchors.verticalCenter: parent.verticalCenter } Words { text: it.text; anchors.verticalCenter: parent.verticalCenter; color: it.modelData.bad ? Theme.bad : Theme.text } } background: Rectangle { radius: 6; color: it.highlighted ? Theme.hover : "transparent" } } }
}
