import QtQuick
import QtQuick.Shapes
import vphone
// The phone's live screen in its black frame with a silver edge, which also makes the picture's round corners.
Item {
    id: s; property alias phone: live.phone; property alias pause: live.pause; property alias touch: live.touch; readonly property int lies: phone ? phone.lies : 0; readonly property bool turned: lies % 180 !== 0; readonly property real wide: phone ? phone.wide : 1398; readonly property real tall: phone ? phone.tall : 2034; property real shape: turned ? wide / tall : tall / wide   // its height for a width of 1
    readonly property real small: Math.min(width, height); property real corner: small * (phone ? phone.corner : 0.055); property real shade: 0; property bool moves: false; onLiesChanged: if (Theme.slow) { moves = true; still.restart(); cover.opacity = 1; uncover.restart() } Behavior on shape { enabled: s.moves; NumberAnimation { duration: Theme.slow + 60; easing.type: Easing.InOutCubic } } Timer { id: still; interval: Theme.slow + 120; onTriggered: s.moves = false } readonly property real rim: Math.max(2, Math.round(small * 0.026)); readonly property real edge: Math.round(rim + Math.max(1.5, small * 0.012)) - rim; implicitHeight: width * shape
    // A box that reaches BY over the screen, with corners as Apple shapes them: the curve starts well before the corner, so no edge is seen where it begins.
    function box(by, r) {
        const l = -by, t = -by, e = width + by, b = height + by, k = Math.min(r, (e - l) / 3.1, (b - t) / 3.1), p = (x, y, sx, sy, u, v) => (x + sx * u * k) + " " + (y + sy * v * k) + " "; if (k <= 0) return `M${l} ${t}H${e}V${b}H${l}Z`
        const in1 = [1.52866, 0], c = [[1.08849, 0], [0.86841, 0], [0.63149, 0.07491], [0.37282, 0.16906], [0.16906, 0.37282], [0.07491, 0.63149], [0, 0.86841], [0, 1.08849], [0, 1.52866]]
        const turn = (x, y, sx, sy, back) => { const q = back ? c.map(a => [a[1], a[0]]) : c, f = back ? [0, 1.52866] : in1; return p(x, y, sx, sy, f[0], f[1]) + "C" + q.map(a => p(x, y, sx, sy, a[0], a[1])).join("") }
        return "M" + turn(l, b, 1, -1, false) + "L" + turn(l, t, 1, 1, true) + "L" + turn(e, t, -1, 1, false) + "L" + turn(e, b, -1, -1, true) + "Z" }
    Rectangle { anchors.fill: parent; color: "#050505" }
    ScreenItem { id: live; anchors.centerIn: parent; width: s.turned ? s.height : s.width; height: s.turned ? s.width : s.height; rotation: s.lies }
    function takeKeys() { live.forceActiveFocus() }
    // A graphics card that has been idle takes up to half a second of work to speed up again: from when the pointer comes near, it gets some that nobody sees.
    Loader { active: s.touch && live.stir; width: 1; height: 1; opacity: 0.004; sourceComponent: ShaderEffectSource { width: 1; height: 1; hideSource: true; live: true; textureSize: Qt.size(2048, 2048)
        sourceItem: Item { width: 2048; height: 2048; Repeater { model: 150; Rectangle { width: 2048; height: 2048; color: "#095a5a5a" } } Rectangle { width: 9; height: 9; NumberAnimation on x { from: 0; to: 2000; duration: 700; running: true } } } } }
    Rectangle { id: cover; anchors.fill: parent; color: "#050505"; opacity: 0; NumberAnimation on opacity { id: uncover; running: false; from: 1; to: 0; duration: 420; easing.type: Easing.InCubic } }                 // while it folds
    Rectangle { anchors.fill: parent; color: "#000000"; opacity: s.shade }   // the display is off; below the frame, which cuts the corners
    Shape { anchors.fill: parent; preferredRendererType: Shape.CurveRenderer
        ShapePath { strokeColor: "transparent"; fillColor: Theme.bg; fillRule: ShapePath.OddEvenFill; PathSvg { path: s.box(s.rim + s.edge + 1, 0) + s.box(s.rim + s.edge, s.corner + s.rim + s.edge) } }          // a very round screen has corners that reach out of its frame
        ShapePath { strokeColor: "transparent"; fillColor: Theme.silver; fillRule: ShapePath.OddEvenFill; PathSvg { path: s.box(s.rim + s.edge, s.corner + s.rim + s.edge) + s.box(0, s.corner) } }
        ShapePath { strokeColor: "transparent"; fillColor: "#050505"; fillRule: ShapePath.OddEvenFill; PathSvg { path: s.box(s.rim, s.corner + s.rim) + s.box(0, s.corner) } } }
    // The Dynamic Island is a hole in the screen: iOS leaves room for it, and draws only what grows out of it.
    Item { anchors.centerIn: parent; width: s.turned ? s.height : s.width; height: s.turned ? s.width : s.height; rotation: s.lies; Rectangle { readonly property real px: parent.width / s.wide; visible: !!s.phone && s.phone.island > 0 && live.picture; width: 375 * px; height: 110 * px; radius: height / 2; color: "black"; anchors.horizontalCenter: parent.horizontalCenter; y: s.phone ? s.phone.island * px - height : 0 } }
    Words { SequentialAnimation on opacity { running: !live.picture && Theme.slow > 0; loops: Animation.Infinite; NumberAnimation { to: 0.45; duration: 900; easing.type: Easing.InOutSine } NumberAnimation { to: 1; duration: 900; easing.type: Easing.InOutSine } } visible: !live.picture && s.width > 120 && !!s.phone; anchors.centerIn: parent; color: "#8b8d92"; text: s.phone ? ({ off: "Off", stopping: "Turning off" })[s.phone.state] || "Starting" : "" }
}
