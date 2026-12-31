import QtQuick
import QtQuick.Controls.Basic
// What the app says: time and text. It follows the end unless one has scrolled up.
Rectangle {
    id: c; property var phone; color: Theme.term; radius: Theme.r; border.color: Theme.line; clip: true
    ListView { id: l; anchors.fill: parent; anchors.margins: 12; anchors.rightMargin: 4; model: c.phone ? c.phone.lines : null; spacing: 5; clip: true; boundsBehavior: Flickable.StopAtBounds; reuseItems: true; ScrollBar.vertical: Bar {}
        property bool end: true; onMovementEnded: end = atYEnd; onCountChanged: if (end || !count) Qt.callLater(positionViewAtEnd); onHeightChanged: if (end) Qt.callLater(positionViewAtEnd)
        delegate: Row { id: r; required property string time; required property string kind; required property string text; spacing: 12; width: ListView.view.width - 10
            Text { id: t; text: r.time; textFormat: Text.PlainText; font.family: Theme.mono; font.pixelSize: 12; color: Theme.dim }
            Text { width: r.width - t.width - 12; wrapMode: Text.Wrap; text: r.text; textFormat: Text.PlainText; font.family: Theme.mono; font.pixelSize: 12; color: r.kind === "error" ? Theme.bad : r.kind === "app" ? Theme.text : Theme.dim } } }
}
