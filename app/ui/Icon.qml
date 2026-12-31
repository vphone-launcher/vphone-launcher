import QtQuick
import QtQuick.Shapes
// Line icons on a 24 grid.
Item {
    id: i; property string name; property color color: Theme.text; property real size: 18; width: size; height: size
    readonly property var paths: ({
        plus: "M12 5V19M5 12H19", play: "M8 5.5V18.5L18.5 12Z", stop: "M7 7H17V17H7Z", home: "M4 11L12 4.5L20 11M6.5 9.5V19.5H17.5V9.5",
        lock: "M7 11V8A5 5 0 0 1 17 8V11M5.5 11H18.5V20H5.5Z", camera: "M4 8H8L9.5 5.5H14.5L16 8H20V19H4ZM12 10A3.2 3.2 0 1 1 11.99 10Z",
        bug: "M8 10A4 4 0 0 1 16 10V15A4 4 0 0 1 8 15ZM4 8L8 10.5M20 8L16 10.5M3.5 14H8M20.5 14H16M5 20L8.6 16.8M19 20L15.4 16.8M9.5 6.5L8 4M14.5 6.5L16 4",
        restart: "M19 12A7 7 0 1 1 16.8 6.9M17 3V7.2H12.8", fold: "M12 6.5V19.5M12 6.5L4 4.5V17.5L12 19.5L20 17.5V4.5Z", panel: "M4 5H20V19H4ZM14.5 5V19", copy: "M9 9H19V19H9ZM15 9V5H5V15H9", more: "M6 12H6.01M12 12H12.01M18 12H18.01",
        system: "M12 4A8 8 0 1 1 11.99 4ZM12 4V20M12 8H18.9M12 12H20M12 16H18.9", sun: "M12 8A4 4 0 1 1 11.99 8ZM12 3V4.5M12 19.5V21M3 12H4.5M19.5 12H21M5.6 5.6L6.7 6.7M17.3 17.3L18.4 18.4M5.6 18.4L6.7 17.3M17.3 6.7L18.4 5.6", moon: "M19.5 14.5A8 8 0 1 1 9.5 4.5A6.3 6.3 0 0 0 19.5 14.5Z", gear: "M5 7H13M17 7H19M5 17H7M11 17H19M15 4.8A2.2 2.2 0 1 1 14.99 4.8ZM9 14.8A2.2 2.2 0 1 1 8.99 14.8Z",
        folder: "M4 6.5H10L12 9H20V18.5H4Z", drop: "M12 4V14M8 10.5L12 14.5L16 10.5M4.5 16V19.5H19.5V16", search: "M10.5 5A5.5 5.5 0 1 1 10.49 5ZM14.8 14.8L19.5 19.5", window: "M4 5H20V19H4ZM4 9H20", down: "M7 10L12 15L17 10", close: "M7 7L17 17M17 7L7 17", check: "M6 12.5L10.2 16.7L18 8",
        sidebar: "M4 5H20V19H4ZM9.5 5V19", sliders: "M4 7H12M18 7H20M4 17H6M12 17H20M15 4.8A2.2 2.2 0 1 1 14.99 4.8ZM9 14.8A2.2 2.2 0 1 1 8.99 14.8Z", doc: "M6 4H14L18 8V20H6ZM9 12H15M9 15.5H15", info: "M12 4A8 8 0 1 1 11.99 4ZM12 11V16M12 8H12.01", record: "M12 5A7 7 0 1 1 11.99 5ZM12 9.5A2.5 2.5 0 1 1 11.99 9.5Z",
        zoomin: "M10.5 5A5.5 5.5 0 1 1 10.49 5ZM14.8 14.8L19.5 19.5M10.5 8.3V12.7M8.3 10.5H12.7", zoomout: "M10.5 5A5.5 5.5 0 1 1 10.49 5ZM14.8 14.8L19.5 19.5M8.3 10.5H12.7", fit: "M4 9V4.5H8.5M15.5 4.5H20V9M20 15V19.5H15.5M8.5 19.5H4V15M9 9.5H15V14.5H9Z", one: "M12 4A8 8 0 1 1 11.99 4ZM10.5 9.8L12.3 8.5V15.5",
        shrink: "M10 19V14H5M5 19L10 14M14 5V10H19M19 5L14 10", grow: "M5 14V19H10M5 19L10.5 13.5M19 10V5H14M19 5L13.5 10.5", turn: "M4.5 10.5H14.5V20H4.5ZM11 4H15A4.5 4.5 0 0 1 19.5 8.5V11M17 8.8L19.5 11.3L22 8.8", closed: "M7.5 5H16.5V19H7.5Z", half: "M12 7.5V18M12 7.5L4 5.5V16L12 18L20 16V5.5Z", open: "M3.5 6H20.5V18H3.5ZM12 6V18",
        pad: "M5 3.5H19V20.5H5ZM10.5 18H13.5", phone: "M8 3.5H16V20.5H8ZM11 17.8H13", duo: "M7 5H17V19H7ZM14.5 7.5H14.51", power: "M12 4V11.5M8 6.8A7 7 0 1 0 16 6.8", trash: "M5 7H19M9.5 7V4.5H14.5V7M7 7L8 19.5H16L17 7" })
    Shape { width: 24; height: 24; scale: i.size / 24; transformOrigin: Item.TopLeft; preferredRendererType: Shape.CurveRenderer
        ShapePath { strokeColor: i.color; strokeWidth: i.name === "more" ? 2.6 : 1.7; fillColor: i.name === "play" || i.name === "stop" ? i.color : "transparent"; capStyle: ShapePath.RoundCap; joinStyle: ShapePath.RoundJoin; PathSvg { path: i.paths[i.name] || "" } } }
}
