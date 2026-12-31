import QtQuick
import QtQuick.Controls.Basic
// On or off. It shows what `on` says, not what was clicked.
AbstractButton { id: f; property bool on: false; implicitWidth: 40; implicitHeight: 24; opacity: enabled ? 1 : 0.45; hoverEnabled: true
    background: Rectangle { radius: 12; color: f.on ? Theme.accent : Theme.hover; border.color: f.visualFocus ? Theme.text : f.on ? "transparent" : Theme.line; border.width: f.visualFocus ? 2 : 1; Behavior on color { ColorAnimation { duration: Theme.quick } } Rectangle { width: 18; height: 18; radius: 9; y: 3; x: f.on ? 19 : 3; color: f.on ? Theme.bg : Theme.dim; Behavior on x { NumberAnimation { duration: Theme.quick; easing.type: Easing.OutQuad } } } } }
