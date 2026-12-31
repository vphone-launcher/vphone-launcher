import QtQuick
import QtQuick.Controls.Basic
// One of a few words, all in sight.
Rectangle { id: s; property var options: []; property int at: 0; signal chosen(int index); implicitHeight: 32; implicitWidth: options.length * 78; radius: 9; color: Theme.bg; border.color: Theme.line; opacity: enabled ? 1 : 0.45
    Rectangle { x: 3 + s.at * width; y: 3; width: (s.width - 6) / Math.max(1, s.options.length); height: s.height - 6; radius: 7; color: Theme.hover; Behavior on x { NumberAnimation { duration: Theme.slow; easing.type: Easing.OutCubic } } }
    Row { anchors.fill: parent; anchors.margins: 3; Repeater { model: s.options; delegate: AbstractButton { id: b; required property string modelData; required property int index; width: (s.width - 6) / s.options.length; height: s.height - 6; onClicked: s.chosen(index); Accessible.name: modelData
        background: Rectangle { radius: 7; color: "transparent"; border.color: Theme.accent; border.width: b.visualFocus ? 2 : 0 } contentItem: Words { text: b.modelData; font.pixelSize: 13; font.weight: Font.Medium; horizontalAlignment: Text.AlignHCenter; color: b.index === s.at || b.hovered ? Theme.text : Theme.dim } } } } }
