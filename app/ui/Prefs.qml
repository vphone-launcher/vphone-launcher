import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
// Settings to try an app with. They are iOS's own, so its Settings app shows them too.
ColumnLayout { id: p; property var phone; readonly property var now: phone.prefs; readonly property bool known: now["text-size"] !== undefined; spacing: 12; Component.onCompleted: phone.askPrefs(); onPhoneChanged: phone.askPrefs()
    Timer { interval: 10000; repeat: true; running: p.phone.on; triggeredOnStart: true; onTriggered: p.phone.askPrefs() }
    ColumnLayout { enabled: p.known; Layout.fillWidth: true; spacing: 12
        Card { Row1 { text: "Appearance"; Segments { options: ["Light", "Dark"]; at: p.now.appearance === "dark" ? 1 : 0; onChosen: i => p.phone.setPref("appearance", i ? "dark" : "light") } }
            Row1 { text: "Text size"; last: true; Slider { id: size; Layout.preferredWidth: 156; from: 1; to: 12; stepSize: 1; snapMode: Slider.SnapAlways; value: p.now["text-size"] || 4; opacity: enabled ? 1 : 0.45; Accessible.name: "Text size"; onPressedChanged: if (!pressed) p.phone.setPref("text-size", value)
                Connections { target: p.phone; function onPrefsChanged() { if (!size.pressed) size.value = p.now["text-size"] || 4 } }
                background: Rectangle { x: size.leftPadding; y: size.topPadding + size.availableHeight / 2 - 2; width: size.availableWidth; height: 4; radius: 2; color: Theme.hover; Rectangle { width: size.visualPosition * parent.width; height: 4; radius: 2; color: Theme.accent } }
                handle: Rectangle { x: size.leftPadding + size.visualPosition * (size.availableWidth - width); y: size.topPadding + size.availableHeight / 2 - 9; width: 18; height: 18; radius: 9; color: Theme.text; border.color: Theme.accent; border.width: size.visualFocus ? 2 : 0 } } } }
        Card { Repeater { model: [["bold-text", "Bold text"], ["contrast", "Increase contrast"], ["reduce-motion", "Reduce motion"], ["reduce-transparency", "Reduce transparency"]]; delegate: Row1 { required property var modelData; required property int index; text: modelData[1]; last: index === 3; Flip { on: !!p.now[parent.parent.modelData[0]]; Accessible.name: parent.parent.modelData[1]; onClicked: p.phone.setPref(parent.parent.modelData[0], !on) } } } } }
    Card { Row1 { text: "Auto-lock"; last: true; Flip { on: !!p.now["auto-lock"]; Accessible.name: "Auto-lock"; onClicked: p.phone.setPref("auto-lock", !on) } } }
    Words { text: p.phone.on ? "These take effect at once, in every app." : "Turn the device on to change these."; color: Theme.dim; font.pixelSize: 12; wrapMode: Text.Wrap; Layout.fillWidth: true } Item { Layout.fillHeight: true }
}
