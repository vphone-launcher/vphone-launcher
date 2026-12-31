import QtQuick
// Which page the right side shows; the one that is shown closes it.
Row { id: t; property var window; spacing: 2; Repeater { model: [["sliders", "Settings"], ["doc", "Output"], ["info", "Device and apps"]]; delegate: IconBtn { required property var modelData; required property int index; glyph: modelData[0]; checked: t.window.panel && t.window.page === index; hint: checked ? "Close (F2)" : modelData[1]; onClicked: t.window.look(index) } } }
