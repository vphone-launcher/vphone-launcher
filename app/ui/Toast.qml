import QtQuick
// A short message at the bottom of the window.
Rectangle {
    id: t; property bool bad: false; function say(s, b) { what.text = s; bad = b; leaving = false; opacity = 1; gone.interval = b ? 8000 : 3500; gone.restart() } z: 100; anchors.horizontalCenter: parent.horizontalCenter; anchors.bottom: parent.bottom; anchors.bottomMargin: opacity > 0 && !leaving ? 76 : 56; property bool leaving: false; Behavior on anchors.bottomMargin { NumberAnimation { duration: Theme.slow; easing.type: Easing.OutCubic } }
    width: Math.min(what.implicitWidth + 32, parent.width - 48); height: what.height + 22; radius: 10; color: Theme.card; border.color: bad ? Theme.bad : Theme.line; opacity: 0; visible: opacity > 0; Behavior on opacity { NumberAnimation { duration: Theme.quick } }
    Words { id: what; anchors.centerIn: parent; width: parent.width - 32; wrapMode: Text.Wrap; maximumLineCount: 5; font.pixelSize: 13; textFormat: Text.PlainText } Timer { id: gone; onTriggered: { t.leaving = true; t.opacity = 0 } } TapHandler { onTapped: t.opacity = 0 }
}
