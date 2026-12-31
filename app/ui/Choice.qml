import QtQuick
import QtQuick.Controls.Basic
// One of several {id, name}. fixed: `at` follows what the owner says, not the click.
Button {
    id: c; property bool fixed: false; property var options: []; property int at: 0; signal chosen(string id); readonly property string value: options[at] ? options[at].id : ""; onOptionsChanged: if (!fixed && at >= options.length) at = 0; implicitHeight: 38; Accessible.name: options[at] ? options[at].name : ""; onClicked: menu.popup(c, 0, height + 4)
    background: Rectangle { radius: Theme.r; color: Theme.bg; border.color: c.visualFocus ? Theme.accent : Theme.line; border.width: c.visualFocus ? 2 : 1 }
    contentItem: Item { Words { anchors.fill: parent; anchors.leftMargin: 6; anchors.rightMargin: 28; text: c.options[c.at] ? c.options[c.at].name : "" } Icon { name: "down"; color: Theme.dim; anchors.right: parent.right; anchors.verticalCenter: parent.verticalCenter } }
    Menus { id: menu; width: c.width; items: c.options.map((o, i) => ({ text: o.name, go: () => { c.chosen(o.id); if (!c.fixed) c.at = i } })) }
}
