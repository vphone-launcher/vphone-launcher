import QtQuick
import "ui"
// The app is one window. A phone gets one of its own only when that is asked for.
QtObject {
    id: app; property var main: null; property var own: ({})
    property Component window: Component { Main { onOwnWindow: p => app.ownWindow(p) } }
    function light(on) { Theme.dark = !on }                           // for tests
    function front(w) { w.show(); w.raise(); w.requestActivate() }
    function showManager() { if (!main) { main = window.createObject(null); main.closing.connect(c => { if (c.accepted) { const w = main; main = null; w.destroy(500) } }) } front(main) }
    function showPhone(p) { if (own[p.id]) return front(own[p.id]); showManager(); main.chosen = p.id }
    function ownWindow(p) { if (!own[p.id]) { const id = p.id, w = window.createObject(null, { only: p }); own[id] = w; w.closing.connect(() => { delete own[id]; w.destroy(500) }) } front(own[p.id]) }
    property Connections gone: Connections { target: phones; function onListChanged() { const now = phones.list.map(p => p.id); for (const id in app.own) if (!now.includes(id)) app.own[id].close() } }
}
