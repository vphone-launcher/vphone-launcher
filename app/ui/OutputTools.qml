import QtQuick
import QtQuick.Layouts
// Search in and copy what an app says.
RowLayout {
    id: o; property var phone; spacing: 2; property bool finding: false
    Field { visible: o.finding; implicitHeight: 30; Layout.preferredWidth: 170; id: f; input.onTextChanged: o.phone.filter = input.text; input.Keys.onEscapePressed: o.toggle() }
    function toggle() { finding = !finding; if (finding) f.input.forceActiveFocus(); else f.input.text = "" }
    IconBtn { glyph: "search"; hint: "Show only lines with a text"; checked: o.finding; onClicked: o.toggle() } IconBtn { glyph: "copy"; hint: "Copy all"; onClicked: o.phone.copyLines() }
}
