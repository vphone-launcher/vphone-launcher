import QtQuick
import QtQuick.Controls.Basic
Button {
    id: b; property string glyph; property string hint; property color tint: Theme.dim; implicitWidth: 34; implicitHeight: 34; padding: 0; scale: down ? 0.9 : 1; Behavior on scale { NumberAnimation { duration: Theme.quick; easing.type: Easing.OutCubic } } opacity: enabled ? 1 : 0.4; Accessible.name: hint; ToolTip.text: hint; ToolTip.visible: hovered; ToolTip.delay: 500
    background: Rectangle { radius: Theme.r; color: b.hovered || b.checked ? Theme.hover : "transparent"; border.color: Theme.accent; border.width: b.visualFocus ? 2 : 0; Behavior on color { ColorAnimation { duration: Theme.quick } } }
    contentItem: Item { Icon { name: b.glyph; anchors.centerIn: parent; color: b.hovered || b.checked ? Theme.text : b.tint; Behavior on color { ColorAnimation { duration: Theme.quick } } } }
}
