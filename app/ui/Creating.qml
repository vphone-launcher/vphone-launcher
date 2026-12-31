import QtQuick
import QtQuick.Layouts
// How far a new device is: a bar for all of it, the step it is at, and how long it still takes.
ColumnLayout { visible: phones.working; spacing: 8
    RowLayout { Layout.fillWidth: true; spacing: 12; Track { part: phones.copied < 0 ? -1 : phones.copied / 100; Layout.fillWidth: true } Words { visible: phones.copied >= 0; text: phones.copied + " %"; color: Theme.dim; font.pixelSize: 13 } }
    Words { text: phones.doing + (phones.left ? (phones.doing ? ". " : "") + phones.left.charAt(0).toUpperCase() + phones.left.slice(1) + "." : ""); color: Theme.dim; font.pixelSize: 13; wrapMode: Text.WordWrap; elide: Text.ElideNone; Layout.fillWidth: true } }
