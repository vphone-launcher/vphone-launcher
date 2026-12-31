import QtQuick
// A word about a model or a version: Ready, Tested, Untested.
Rectangle { id: b; property string text; property color color1: Theme.dim; implicitWidth: t.implicitWidth + 14; implicitHeight: 20; radius: 10; color: "transparent"; border.color: Qt.alpha(b.color1, 0.45); Words { id: t; anchors.centerIn: parent; text: b.text; color: b.color1; font.pixelSize: 11; font.weight: Font.Medium } }
