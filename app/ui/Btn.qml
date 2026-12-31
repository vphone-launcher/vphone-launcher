import QtQuick
import QtQuick.Controls.Basic
Button {
    id: b; property bool primary: false; property bool danger: false; property string glyph; property string hint; scale: down ? 0.97 : 1; Behavior on scale { NumberAnimation { duration: Theme.quick; easing.type: Easing.OutCubic } } implicitHeight: 34; implicitWidth: row.implicitWidth + 26; focusPolicy: Qt.StrongFocus; Accessible.name: text; hoverEnabled: true
    readonly property color ink: primary ? Theme.bg : danger ? Theme.bad : Theme.text; opacity: enabled ? 1 : 0.45; Keys.onReturnPressed: clicked()
    HoverHandler { id: over } ToolTip.text: hint; ToolTip.visible: hint && over.hovered; ToolTip.delay: 400
    background: Rectangle { radius: Theme.r; color: b.primary ? (b.hovered ? Qt.darker(Theme.text, 1.08) : Theme.text) : b.hovered ? Theme.hover : Theme.card; border.color: b.visualFocus ? Theme.accent : b.primary ? "transparent" : Theme.line; border.width: b.visualFocus ? 2 : 1; Behavior on color { ColorAnimation { duration: Theme.quick } } }
    contentItem: Item { implicitWidth: row.implicitWidth; Row { id: row; anchors.centerIn: parent; spacing: 7
        Icon { visible: b.glyph; name: b.glyph; size: 16; color: b.ink; anchors.verticalCenter: parent.verticalCenter }
        Words { text: b.text; font.pixelSize: 13; font.weight: Font.Medium; color: b.ink; anchors.verticalCenter: parent.verticalCenter } } }
}
