import QtQuick
import QtQuick.Layouts
// The app being worked on, and what it says.
ColumnLayout { id: o; property var phone; signal runPath(string path); signal showApps(); spacing: 12; readonly property var app: phone.apps.find(a => (phone.source && a.from === phone.source) || a.name === phone.current) || { name: phone.current, icon: "" }
    Item { visible: !o.phone.current; Layout.fillWidth: true; Layout.fillHeight: true; ColumnLayout { anchors.centerIn: parent; width: parent.width - 32; spacing: 8; Words { text: "Nothing runs yet"; font.weight: Font.Medium; Layout.alignment: Qt.AlignHCenter } Words { text: "Drop a project folder, an .app or an .ipa on the window. What it says appears here, and a crash is shown with its functions and lines."; color: Theme.dim; font.pixelSize: 13; wrapMode: Text.Wrap; horizontalAlignment: Text.AlignHCenter; Layout.fillWidth: true }
        Choose { Layout.alignment: Qt.AlignHCenter; Layout.topMargin: 8; text: "Run an app…"; onChosen: path => o.runPath(path) } } }
    RowLayout { visible: !!o.phone.current; Layout.fillWidth: true; spacing: 12; AppIcon { app: o.app; width: 40; height: 40 }
        ColumnLayout { spacing: 1; Layout.fillWidth: true; Words { text: o.phone.current; font.weight: Font.DemiBold; Layout.fillWidth: true } Words { text: ({ building: "Building", running: "Running", ended: "Ended", crashed: "Crashed", failed: "Stopped with an error" })[o.phone.phase] || ""; color: o.phone.phase === "failed" || o.phone.phase === "crashed" ? Theme.bad : Theme.dim; font.pixelSize: 12; Layout.fillWidth: true } }
        IconBtn { visible: o.phone.phase === "building" || o.phone.phase === "running"; glyph: "stop"; hint: "Stop"; tint: Theme.text; onClicked: o.phone.stopCurrent() } IconBtn { glyph: "close"; hint: "Back to the apps"; onClicked: { o.phone.current = ""; o.showApps() } } }
    RowLayout { visible: !!o.phone.current; Layout.fillWidth: true; spacing: 8; Btn { text: o.phone.source ? "Run again" : "Open again"; glyph: "play"; primary: true; Layout.fillWidth: true; onClicked: o.phone.again() } Btn { text: "Debug"; glyph: "bug"; Layout.fillWidth: true; onClicked: o.phone.source ? o.phone.debug(o.phone.source, false) : o.phone.debug(o.app.id, true) } }
    RowLayout { visible: !!o.phone.current; Layout.fillWidth: true; spacing: 2; Words { text: "Output"; color: Theme.dim; font.pixelSize: 13; Layout.fillWidth: true } OutputTools { phone: o.phone } }
    Console { visible: !!o.phone.current; Layout.fillWidth: true; Layout.fillHeight: true; phone: o.phone }
}
