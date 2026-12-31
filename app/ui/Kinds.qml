import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
// Which iPhone or iPad, and with which version. Every model runs the system that Apple makes for it.
ColumnLayout { id: k; property string value; property string ios; signal picked(string model, string ios); spacing: 10
    readonly property var kind: phones.kinds.find(x => x.model === value) || ({ versions: [] }); readonly property var version: kind.versions.find(v => v.ios === ios) || ({ ios: "", tested: false, ready: false })
    property int tab: 0; readonly property string sought: find.value.trim().toLowerCase(); readonly property var shown: phones.kinds.filter(x => sought ? x.model.toLowerCase().includes(sought) : tab === 0 ? x.ready || x.tested : x.pad === (tab === 2)); property real rows: 5.5
    function best(m) { const l = m.versions; return (l.find(v => v.ready) || l.find(v => v.tested) || l.find(v => v.near) || l[0]).ios }
    Component.onCompleted: if (kind.model && !kind.ready && !kind.tested) tab = kind.pad ? 2 : 1
    RowLayout { Layout.fillWidth: true; spacing: 10; Segments { options: ["Tested", "iPhone", "iPad"]; at: k.sought ? -1 : k.tab; onChosen: i => { find.value = ""; k.tab = i } }
        Item { Layout.fillWidth: true; implicitHeight: 32; Field { id: find; anchors.fill: parent; input.anchors.leftMargin: 32 } Icon { name: "search"; size: 16; color: Theme.dim; x: 9; anchors.verticalCenter: parent.verticalCenter } Words { visible: !find.value; text: "Search"; color: Theme.dim; font.pixelSize: 13; x: 33; anchors.verticalCenter: parent.verticalCenter } } }
    Rectangle { Layout.fillWidth: true; implicitHeight: k.rows * 44 + 2; radius: 12; color: Theme.bg; border.color: Theme.line
        Words { visible: !k.shown.length; anchors.centerIn: parent; text: "No model is called that"; color: Theme.dim; font.pixelSize: 13 }
        ListView { id: l; anchors.fill: parent; anchors.margins: 1; clip: true; boundsBehavior: Flickable.StopAtBounds; model: k.shown; ScrollBar.vertical: Bar {} topMargin: 4; bottomMargin: 4; Accessible.name: "Models"
            delegate: AbstractButton { id: b; required property var modelData; readonly property bool chosen: modelData.model === k.value; width: l.width; height: 44; onClicked: k.picked(modelData.model, chosen ? k.ios : k.best(modelData)); Accessible.name: modelData.model + (modelData.ready ? ", ready" : modelData.tested ? ", tested" : ", untested")
                background: Rectangle { anchors.fill: parent; anchors.leftMargin: 5; anchors.rightMargin: 9; anchors.topMargin: 1; anchors.bottomMargin: 1; radius: 9; color: b.chosen || b.hovered ? Theme.hover : "transparent"; border.color: Theme.accent; border.width: b.visualFocus || b.chosen ? 1.5 : 0; Behavior on color { ColorAnimation { duration: Theme.quick } } }
                contentItem: RowLayout { spacing: 10; Icon { Layout.leftMargin: 14; name: b.modelData.pad ? "pad" : b.modelData.folds ? "duo" : "phone"; size: 22; color: b.chosen ? Theme.accent : Theme.dim } Words { text: b.modelData.model; font.weight: Font.Medium; Layout.fillWidth: true } Words { visible: !!b.modelData.inches; text: b.modelData.inches + "″"; color: Theme.dim; font.pixelSize: 12 }
                    Badge { Layout.rightMargin: 20; text: b.modelData.ready ? "Ready" : b.modelData.tested ? "Tested" : "Untested"; color1: b.modelData.ready ? Theme.good : b.modelData.tested ? Theme.accent : Theme.dim } } } } }
    RowLayout { Layout.fillWidth: true; spacing: 10; Words { text: (k.kind.os || "iOS") + " version"; color: Theme.dim; font.pixelSize: 13 } Item { Layout.fillWidth: true }
        Choice { Layout.preferredWidth: 250; fixed: true; options: k.kind.versions.map((v, i) => ({ id: v.ios, name: v.ios + (v.ready ? ", ready" : v.tested ? ", tested" : ", untested") })); at: Math.max(0, k.kind.versions.findIndex(v => v.ios === k.ios)); onChosen: id => k.picked(k.value, id) } }
}
