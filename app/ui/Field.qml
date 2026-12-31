import QtQuick
Rectangle {
    id: f; property alias value: t.text; property alias input: t; signal accepted(); implicitHeight: 38; radius: Theme.r; color: Theme.bg; border.color: t.activeFocus ? Theme.accent : Theme.line; border.width: t.activeFocus ? 2 : 1
    TextInput { id: t; anchors.fill: parent; anchors.leftMargin: 12; anchors.rightMargin: 12; verticalAlignment: TextInput.AlignVCenter; color: Theme.text; selectionColor: Theme.accent; selectedTextColor: Theme.bg; font.pixelSize: 14; selectByMouse: true; clip: true; activeFocusOnTab: true; onAccepted: f.accepted() }
}
