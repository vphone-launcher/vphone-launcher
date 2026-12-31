import QtQuick
import QtQuick.Controls.Basic as C
import QtQuick.Layouts
import QtQuick.Window
import QtCore
import "ui"
// The window: the phones on the left, the chosen one's live screen in the middle, and what can be set and seen of it on the right. Compact, it is only the phone.
Window {
    id: w; property var only: null; signal ownWindow(var phone); property string chosen: ""; property bool compact: !!only || saved.compact; property bool leaving: false; property bool stay: false; property bool startNext: false
    readonly property bool setup: !only && (chosen === "setup" || !phones.list.length); readonly property var phone: only || (setup ? null : phones.list.find(p => p.id === chosen) || phones.list[0] || null)
    readonly property bool panel: !compact && !setup && saved.panel && width >= 660; readonly property bool side: !compact && phones.list.length > 0 && saved.side && width - (panel ? 340 : 0) >= 560
    width: compact ? 480 : saved.width; height: compact ? 780 : saved.height; minimumWidth: compact ? 300 : 620; minimumHeight: 460; title: phone ? phone.name : "vPhone Launcher"; color: Theme.bg
    Settings { id: saved; category: "window"; property int width: 1280; property int height: 840; property bool compact: false; property bool side: true; property bool panel: true; property int page: 2; property int tab: 1 }
    readonly property bool getting: !!phones.step && !phones.elsewhere
    onClosing: c => { if (only) return; if (!stay && (getting || phones.list.some(p => p.on))) { c.accepted = false; ending.open(); return } if (!compact) { saved.width = width; saved.height = height } }
    function choose() { if (chosen !== "setup" && !phones.list.some(p => p.id === chosen)) { const p = phones.list.find(p => p.on) || phones.list[0]; chosen = p ? p.id : "" } }
    function squeeze(on) { settled = false; canvas.scaled = 0; if (on) { saved.width = width; saved.height = height } saved.compact = on; if (on) { height = Math.min(height, 780); width = Math.max(320, (height - 150) / (phone ? phone.lies % 180 ? phone.wide / phone.tall : phone.tall / phone.wide : 1.45) + 40) } else { width = saved.width; height = saved.height } }
    function look(page) { if (saved.panel && panel && saved.page === page) saved.panel = false; else { saved.page = page; saved.panel = true } }
    function run(path) { saved.page = 1; saved.panel = true; phone.run(path) }
    function add() { if (phones.clean) making.ask(""); else chosen = "setup" } function get(model, ios) { making.close(); phones.want(model, ios); chosen = "setup" }
    function remove(p) { sure.ask("Delete " + p.name + "?", "Its apps and all its data are deleted. This can't be undone.", "Delete", () => phones.remove(p)) }
    function menuOf(p) { const on = p.on, busy = p.state === "starting" || p.state === "stopping"; return [on ? { text: "Turn off", glyph: "power", off: busy, go: () => p.stop() } : { text: "Turn on", glyph: "power", off: busy, go: () => p.start() }].concat(on ? [{ text: "Restart", glyph: "restart", off: busy, go: () => p.restart() }] : [], only ? [] : [{ text: "Open in a separate window", glyph: "window", go: () => w.ownWindow(p) }], [{ text: "Show its files", glyph: "folder", go: () => p.showDisk() }], only ? [] : [{ text: "Duplicate…", glyph: "copy", off: p.state !== "off", go: () => making.ask(p.id) }, { text: "Delete…", glyph: "trash", bad: true, off: p.state !== "off", go: () => w.remove(p) }]) }
    Component.onCompleted: choose(); onActiveChanged: if (active && !(activeFocusItem instanceof TextInput)) canvas.takeKeys()
    Connections { target: phones; function onListChanged() { w.choose() } function onNote(text) { if (!w.only) toast.say(text, false) }
        function onMade(id) { if (w.only) return; w.chosen = id; making.close(); if (w.startNext) { w.startNext = false; const p = phones.list.find(p => p.id === id); if (p) p.start() } } function onSetupDone(why) { if (why && !w.only) w.chosen = "setup" }
        function onProblem(text) { if (w.only) return; if (making.visible) { making.wrong = text; named.input.forceActiveFocus(); named.input.selectAll() } else toast.say(text, true) } }
    Connections { target: w.phone; ignoreUnknownSignals: true; function onProblem(text) { toast.say(text, true) } function onNote(text) { toast.say(text, false) } }
    Shortcut { sequence: "F2"; onActivated: saved.panel = !saved.panel } Shortcut { sequence: "F3"; enabled: !!w.phone && w.phone.folds; onActivated: w.phone.fold() } Shortcut { sequence: "Ctrl+Right"; enabled: !!w.phone && w.phone.on && !w.phone.unfolded; onActivated: w.phone.rotate("next") } Shortcut { sequence: "Ctrl+Left"; enabled: !!w.phone && w.phone.on && !w.phone.unfolded; onActivated: w.phone.rotate("back") } Shortcut { sequence: "F4"; enabled: !w.only; onActivated: w.squeeze(!w.compact) } Shortcut { sequence: "F5"; enabled: !!w.phone; onActivated: w.phone.again() }
    RowLayout { anchors.fill: parent; spacing: 0
        // Both sides slide, once the window is there.
        Item { visible: slim.width > 0; clip: true; Layout.preferredWidth: slim.width; Layout.fillHeight: true; Item { id: slim; width: w.side ? 248 : 0; Behavior on width { enabled: w.settled; NumberAnimation { duration: Theme.slow; easing.type: Easing.OutCubic } } }
            Sidebar { width: 248; height: parent.height; anchors.right: parent.right; window: w; onHide: saved.side = false } }
        ColumnLayout { Layout.fillWidth: true; Layout.fillHeight: true; spacing: 0
            RowLayout { Layout.fillWidth: true; Layout.preferredHeight: 56; Layout.leftMargin: 14; Layout.rightMargin: 12; spacing: 8
                Pill { visible: !w.side && !w.compact && phones.list.length > 0; IconBtn { glyph: "sidebar"; hint: "Show the devices"; onClicked: { saved.side = true; if (!w.side) saved.panel = false } } }
                ColumnLayout { Layout.fillWidth: true; Layout.leftMargin: 4; spacing: 0; Headline { text: w.phone ? w.phone.name : "Set up"; font.pixelSize: 17; Layout.fillWidth: true } Words { visible: !!w.phone; text: w.phone ? w.phone.system.split(", ").pop() + (w.phone.dark ? ", display off" : "") : ""; color: Theme.dim; font.pixelSize: 12; Layout.fillWidth: true } }
                Looks { visible: w.setup && !w.side && !w.compact; Layout.fillWidth: false }
                Pill { visible: !w.compact && !!w.phone && w.phone.on && w.width - (w.side ? 248 : 0) - (w.panel ? 340 : 0) > 470
                    IconBtn { glyph: "zoomout"; hint: "Smaller"; onClicked: canvas.zoom(1 / 1.25) } IconBtn { glyph: "fit"; hint: "Fit the window"; checked: !canvas.scaled; onClicked: canvas.scaled = 0 } IconBtn { glyph: "one"; hint: "Every pixel of the device"; checked: canvas.scaled === 1; onClicked: canvas.scaled = 1 } IconBtn { glyph: "zoomin"; hint: "Larger"; onClicked: canvas.zoom(1.25) } }
                Pill { visible: !!w.phone; IconBtn { visible: !w.only; glyph: w.compact ? "grow" : "shrink"; hint: w.compact ? "Show all controls (F4)" : "Only the device (F4)"; onClicked: w.squeeze(!w.compact) } IconBtn { id: more; glyph: "more"; hint: "More"; onClicked: menu.popup(more, more.width - menu.width, more.height + 8); Menus { id: menu; width: 236; items: w.phone ? w.menuOf(w.phone) : [] } } }
                Pill { visible: !w.compact && !w.panel && !!w.phone; PanelTabs { window: w } } }
            Item { Layout.fillWidth: true; Layout.fillHeight: true
                Canvas { id: canvas; anchors.fill: parent; phone: w.phone; visible: !w.setup; compact: w.compact }
                Loader { anchors.fill: parent; active: w.setup; sourceComponent: Setup { onMake: name => { w.startNext = true; phones.create(name, "", phones.wanted, phones.wantedIos, phones.little) } } } } }
        Item { visible: thin.width > 0; clip: true; Layout.preferredWidth: thin.width; Layout.fillHeight: true; Item { id: thin; width: w.panel ? 340 : 0; Behavior on width { enabled: w.settled; NumberAnimation { duration: Theme.slow; easing.type: Easing.OutCubic } } }
        Rectangle { width: 340; height: parent.height; color: Theme.side
            Rectangle { width: 1; height: parent.height; color: Theme.line }
            ColumnLayout { anchors.fill: parent; anchors.leftMargin: 1; spacing: 0
                RowLayout { Layout.fillWidth: true; Layout.preferredHeight: 56; Layout.leftMargin: 16; Layout.rightMargin: 12; Headline { text: ["Settings", "Output", "Device"][saved.page]; font.pixelSize: 17; Layout.fillWidth: true } Pill { PanelTabs { window: w } } }
                Loader { Layout.fillWidth: true; Layout.fillHeight: true; Layout.margins: 14; Layout.topMargin: 6; active: thin.width > 0 && !!w.phone; sourceComponent: [prefs, output, info][saved.page]; onLoaded: if (Theme.slow) turn.restart(); ParallelAnimation { id: turn; NumberAnimation { target: side.item; property: "opacity"; from: 0; to: 1; duration: Theme.slow } NumberAnimation { target: side.item; property: "y"; from: 8; to: 0; duration: Theme.slow; easing.type: Easing.OutCubic } } id: side } } } } }
    property bool settled: false; Timer { running: !w.settled && w.visible; interval: 400; onTriggered: w.settled = true }
    readonly property int page: saved.page
    Component { id: prefs; Prefs { phone: w.phone } } Component { id: output; Output { phone: w.phone; onRunPath: path => w.run(path); onShowApps: { saved.page = 2; saved.tab = 1 } } }
    Component { id: info; Info { phone: w.phone; tab: saved.tab; onTabbed: i => saved.tab = i; onRunPath: path => w.run(path); onOpened: saved.page = 1; onRemoveApp: a => { const p = w.phone; sure.ask("Remove " + a.name + "?", "The app and its data on " + p.name + " are deleted.", "Remove", () => p.removeApp(a.id)) } } }
    DropArea { id: drop; anchors.fill: parent; enabled: !!w.phone; keys: ["text/uri-list"]; onDropped: d => { if (d.hasUrls) w.run(phones.fileOf(d.urls[0])) } }
    Rectangle { visible: drop.containsDrag; anchors.fill: parent; color: "transparent"; border.color: Theme.accent; border.width: 3 }
    Toast { id: toast }
    Sheet { id: sure; property var go; function ask(t, n, verb, f) { title = t; about.text = n; yes.text = verb; go = f; open() }
        Words { id: about; color: Theme.dim; wrapMode: Text.Wrap; Layout.fillWidth: true }
        RowLayout { Layout.fillWidth: true; Layout.topMargin: 14; spacing: 8; Item { Layout.fillWidth: true } Btn { text: "Cancel"; onClicked: sure.close() } Btn { id: yes; danger: true; onClicked: { sure.close(); sure.go() } } } }
    // Closing the window with something still going on: a phone that is on keeps its memory, a download stops.
    Sheet { id: ending; readonly property var on: phones.list.filter(p => p.on); title: getting ? "The setup isn't finished yet" : on.length === 1 ? on[0].name + " is still on" : on.length + " devices are still on"
        Words { color: Theme.dim; wrapMode: Text.Wrap; Layout.fillWidth: true; text: getting ? "Closing stops it. What is downloaded stays, and it goes on from there next time." : (ending.on.length === 1 ? "It" : "They") + " can stay on without the window, using " + ending.on.reduce((n, p) => n + p.memory, 0).toFixed(1) + " GB of memory. Open the app again to see " + (ending.on.length === 1 ? "it." : "them.") }
        Timer { running: w.leaving; interval: 200; repeat: true; onTriggered: if (!getting && !phones.list.some(p => p.on)) { w.leaving = false; w.stay = true; ending.close(); w.close() } }
        RowLayout { Layout.fillWidth: true; Layout.topMargin: 14; spacing: 8; Btn { text: "Cancel"; enabled: !w.leaving; onClicked: ending.close() } Item { Layout.fillWidth: true } Btn { visible: !getting && !w.leaving; text: "Leave on"; onClicked: { w.stay = true; ending.close(); w.close() } }
            Btn { text: w.leaving ? "Turning off" : getting ? "Stop and close" : "Turn off"; primary: true; enabled: !w.leaving; onClicked: { w.leaving = true; phones.stopSetup(); for (const p of ending.on) p.stop() } } } }
    Sheet { id: making; width: 540; title: from.name ? "Duplicate " + from.name : "New device"; property string wrong; property string kind; property string ios; readonly property string os: kind.startsWith("iPad") ? "iPadOS" : "iOS"; readonly property var version: (phones.kinds.find(k => k.model === kind) || { versions: [] }).versions.find(v => v.ios === ios) || ({ ready: false, tested: false }); readonly property bool here: !!from.name || version.ready; property var from: ({ id: "", name: "" })
        function ask(id) { wrong = ""; if (!kind || !version.ready) { const r = phones.kinds.filter(k => k.ready), k = r[r.length - 1]; kind = k ? k.model : phones.wanted; ios = k ? k.versions.find(v => v.ready).ios : phones.wantedIos } const p = id ? phones.list.find(p => p.id === id) : null; from = p ? { id: id, name: p.name } : { id: "", name: "" }; named.value = phones.free(p ? p.name + " copy" : kind); open(); named.input.forceActiveFocus(); named.input.selectAll() }
        function make() { if (!here) return w.get(kind, ios); if (!phones.working && named.input.text.trim()) { wrong = ""; phones.create(named.input.text.trim(), from.id, kind, ios, !from.id && slimmer.on) } }
        Words { text: "Name"; color: Theme.dim; font.pixelSize: 13 } Field { id: named; Layout.fillWidth: true; onAccepted: making.make() }
        Words { text: "Model"; color: Theme.dim; font.pixelSize: 13; Layout.topMargin: 8; visible: tiles.visible } Kinds { id: tiles; visible: !making.from.name; Layout.fillWidth: true; rows: Math.max(1.5, Math.min(5.5, (w.height - 490) / 38)); value: making.kind; ios: making.ios; onPicked: (m, v) => { if (named.input.text === phones.free(making.kind)) named.value = phones.free(m); making.kind = m; making.ios = v } }
        Words { text: making.here ? "Devices of a model share its system files. A new one takes " + (phones.shares ? "almost no disk space until you use it." : "3 to 6 GB of disk space.") : making.os + " " + making.ios + " for " + making.kind + " has to be set up first, which is done once." + (making.version.tested ? "" : " Nobody has tried it here yet, so it may not start."); color: Theme.dim; font.pixelSize: 12; wrapMode: Text.Wrap; Layout.fillWidth: true; Layout.topMargin: 6 }
        RowLayout { visible: !making.from.name && making.here; Layout.fillWidth: true; Layout.topMargin: 10; spacing: 12; ColumnLayout { Layout.fillWidth: true; spacing: 2; Words { text: "Slim" } Words { text: "Needs about 40 % less memory. Widgets, push notifications, Siri, search and iCloud are off, and most of Apple's apps are left out, as in Xcode's simulator. The first slim device of an iOS version takes some minutes longer."; color: Theme.dim; font.pixelSize: 12; wrapMode: Text.Wrap; Layout.fillWidth: true } } Flip { id: slimmer; on: phones.little; Accessible.name: "Slim"; onClicked: on = !on } }
        Words { visible: making.wrong; text: making.wrong; color: Theme.bad; wrapMode: Text.Wrap; Layout.fillWidth: true }
        Creating { Layout.fillWidth: true; Layout.topMargin: 14 }
        RowLayout { Layout.fillWidth: true; Layout.topMargin: 14; spacing: 8; Item { Layout.fillWidth: true } Btn { text: phones.working ? "Hide" : "Cancel"; onClicked: making.close() } Btn { text: phones.working ? "Creating" : making.here ? "Create device" : "Set up"; primary: true; enabled: !phones.working && named.input.text.trim(); onClicked: making.make() } } }
}
