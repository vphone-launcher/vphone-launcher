import QtQuick
import QtQuick.Shapes
// An app's own icon, or its first letter.
Item {
    id: a; property var app; width: 36; height: 36; readonly property bool own: pic.status === Image.Ready
    Rectangle { visible: !a.own; anchors.fill: parent; radius: width * 0.25; color: ["#3f6fd8", "#8a55c9", "#c43f5b", "#28805a", "#a8621c", "#3a7f93"][Array.from(a.app.name).reduce((n, c) => n + c.charCodeAt(0), 0) % 6]; Words { anchors.centerIn: parent; text: a.app.name[0] || ""; font.pixelSize: a.width * 0.47; font.weight: Font.DemiBold; color: "white" } }
    Image { id: pic; visible: false; source: a.app.icon ? "image://icon/" + encodeURIComponent(a.app.icon) : ""; sourceSize: Qt.size(120, 120); asynchronous: true }
    Shape { visible: a.own; anchors.fill: parent; preferredRendererType: Shape.CurveRenderer; ShapePath { strokeColor: "transparent"; fillItem: pic; fillTransform: PlanarTransform.fromScale(a.width / 120, a.height / 120, 1); PathRectangle { width: a.width; height: a.height; radius: a.width * 0.25 } } }
}
