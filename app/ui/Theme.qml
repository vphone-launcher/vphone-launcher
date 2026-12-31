pragma Singleton
import QtQuick
import QtCore
// Colours, sizes and fonts of the whole app. Follows the desktop's light or dark setting, or what was chosen in the app (Looks.qml). They are the logo's and the website's: the sky, the pelican's bill, its navy, the silver of the devices. Blue is for what can be tapped or is chosen.
QtObject {
    id: t
    property string look: "auto"                  // or light, dark
    property Settings kept: Settings { category: "app"; property alias look: t.look }
    property bool dark: look === "auto" ? Qt.styleHints.colorScheme !== Qt.ColorScheme.Light : look !== "light"
    // The title bar and the system's own dialogs go along where Qt can ask for it (6.8 and newer)
    function tell() { try { Qt.styleHints.colorScheme = look === "auto" ? Qt.ColorScheme.Unknown : look === "light" ? Qt.ColorScheme.Light : Qt.ColorScheme.Dark } catch (e) {} }
    onLookChanged: tell()
    readonly property color bg: dark ? "#0f1b2b" : "#f7fafc"
    readonly property color side: dark ? "#132236" : "#e9f2f8"
    readonly property color card: dark ? "#1a2b40" : "#ffffff"
    readonly property color hover: dark ? "#26394f" : "#d9e7f1"
    readonly property color line: dark ? "#2d4159" : "#c8d8e4"
    readonly property color text: dark ? "#edf4f9" : "#14233a"
    readonly property color dim: dark ? "#a9bccd" : "#4c5e73"
    readonly property color accent: dark ? "#8db4ff" : "#2f6bed"
    readonly property color good: dark ? "#6fd39a" : "#1a7d48"
    readonly property color bad: dark ? "#ff8f82" : "#b93a2d"
    readonly property color term: dark ? "#0a1420" : "#fbfdfe"
    readonly property color sky: dark ? "#1f4468" : "#a8d5f0"
    readonly property color bill: dark ? "#ffb52e" : "#f08a1f"
    readonly property color silver: dark ? "#c9d6e0" : "#a5b7c5"
    readonly property color black: "#0b1018"      // a device's edge
    readonly property FontLoader bricolage: FontLoader { source: "bricolage.ttf" }
    readonly property string head: bricolage.name
    readonly property string mono: "JetBrainsMono Nerd Font, JetBrains Mono, Cascadia Mono, monospace"
    readonly property int r: 8
    // How long things take to move: a glance, a panel. Nothing moves where the desktop asks for less motion.
    readonly property bool still: { const a = Qt.styleHints.accessibility; return !!a && a.motionPreference === 1 }
    readonly property int quick: still ? 0 : 120
    readonly property int slow: still ? 0 : 240
}
