import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
// What a phone is, and the apps on it.
ColumnLayout { id: o; property var phone; property int tab: 1; signal tabbed(int index); signal removeApp(var app); signal runPath(string path); signal opened(); spacing: 12
    Segments { Layout.fillWidth: true; options: ["Info", "Apps"]; at: o.tab; onChosen: i => o.tabbed(i) }
    ColumnLayout { visible: o.tab === 0; Layout.fillWidth: true; Layout.fillHeight: true; spacing: 12
        RowLayout { Layout.fillWidth: true; spacing: 8; Field { id: name; Layout.fillWidth: true; onAccepted: o.phone.rename(value); Component.onCompleted: value = o.phone.name; Connections { target: o; function onPhoneChanged() { name.value = o.phone.name } } } Btn { text: "Rename"; visible: name.value.trim() && name.value.trim() !== o.phone.name; onClicked: o.phone.rename(name.value) } }
        Card { Row1 { text: "Model"; says: o.phone.system.split(", ")[0] } Row1 { text: "Version"; says: o.phone.system.split(", ")[1] || "" } Row1 { text: "Identifier"; says: o.phone.id } Row1 { text: "Memory in use"; says: o.phone.on ? o.phone.memory.toFixed(1) + " GB" : "Off"; last: true } }
        Card { Row1 { text: "Slim"; last: true; Flip { on: o.phone.slim; Accessible.name: "Slim"; onClicked: o.phone.setSlim(!on) } } }
        Words { text: "Needs about 40 % less memory and starts faster. Widgets, push notifications, Siri, search and iCloud are off." + (o.phone.on ? " A change counts from the next start." : ""); color: Theme.dim; font.pixelSize: 12; wrapMode: Text.Wrap; Layout.fillWidth: true }
        Card { Row1 { text: "Files"; last: true; Btn { text: "Open folder"; glyph: "folder"; onClicked: o.phone.showDisk() } } }
        Words { text: "Its disk is a folder on this computer."; color: Theme.dim; font.pixelSize: 12; wrapMode: Text.Wrap; Layout.fillWidth: true } Item { Layout.fillHeight: true } }
    ColumnLayout { visible: o.tab === 1; Layout.fillWidth: true; Layout.fillHeight: true; spacing: 12
        ListView { visible: count; Layout.fillWidth: true; Layout.fillHeight: true; Layout.leftMargin: -6; Layout.rightMargin: -6; clip: true; spacing: 2; boundsBehavior: Flickable.StopAtBounds; model: o.phone.apps; ScrollBar.vertical: Bar {}
            delegate: AppRow { required property var modelData; width: ListView.view.width; app: modelData; phone: o.phone; onStarted: o.opened(); onRemove: o.removeApp(modelData) } }
        Item { visible: !o.phone.apps.length; Layout.fillWidth: true; Layout.fillHeight: true; ColumnLayout { anchors.centerIn: parent; width: parent.width - 40; spacing: 8; Words { text: "No apps of yours yet"; font.weight: Font.Medium; Layout.alignment: Qt.AlignHCenter } Words { text: "Drop a project folder, an .app or an .ipa on the window. It is built, installed and opened."; color: Theme.dim; font.pixelSize: 13; wrapMode: Text.Wrap; horizontalAlignment: Text.AlignHCenter; Layout.fillWidth: true } } }
        Choose { Layout.fillWidth: true; text: "Run an app…"; glyph: "plus"; onChosen: path => o.runPath(path) } }
}
