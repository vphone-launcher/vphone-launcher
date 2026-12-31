import QtQuick
import QtQuick.Layouts
Rectangle {
    id: a; property var app; property var phone; property bool canRemove: true; signal remove(); signal started(); height: 56; radius: Theme.r; color: h.hovered ? Theme.hover : "transparent"
    HoverHandler { id: h }
    RowLayout { anchors.fill: parent; anchors.leftMargin: 10; anchors.rightMargin: 8; spacing: 2
        AppIcon { app: a.app; Layout.rightMargin: 10 }
        ColumnLayout { spacing: 1; Layout.fillWidth: true
            RowLayout { spacing: 8; Words { text: a.app.name; font.weight: Font.Medium } Dot { lit: true; visible: a.app.runs } }
            Words { text: a.app.from || a.app.id + ", " + a.app.version; elide: a.app.from ? Text.ElideMiddle : Text.ElideRight; color: Theme.dim; font.pixelSize: 12; Layout.fillWidth: true } }
        IconBtn { glyph: a.app.runs ? "stop" : "play"; hint: a.app.runs ? "Stop" : a.app.from ? "Run" : "Open"; tint: Theme.text; onClicked: { if (a.app.runs) return a.phone.closeApp(a.app.id); if (a.app.from) a.phone.run(a.app.from); else a.phone.open(a.app.id, a.app.name); a.started() } }
        IconBtn { glyph: "bug"; hint: a.app.runs ? "Attach the debugger" : "Debug from the start"; enabled: a.app.runs || !!a.app.from; onClicked: a.phone.debug(a.app.runs ? a.app.id : a.app.from, a.app.runs) }
        IconBtn { id: more; glyph: "more"; hint: "More"; onClicked: menu.popup(more, more.width - menu.width, more.height + 2)
            Menus { id: menu; items: [{ text: "Bring to the front", go: () => a.phone.open(a.app.id, a.app.name) }].concat(a.app.from ? [{ text: "Build and run", go: () => a.phone.run(a.app.from) }] : [], a.phone.on ? [{ text: "Show its files", go: () => a.phone.showFiles(a.app.id) }] : [], a.canRemove && a.phone.on ? [{ text: "Remove…", bad: true, go: () => a.remove() }] : []) } } }
}
