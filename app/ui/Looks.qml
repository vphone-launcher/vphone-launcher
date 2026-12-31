import QtQuick
import QtQuick.Layouts
// Light or dark for this app; the phone's own is in its settings.
RowLayout { spacing: 8; Words { text: "App theme"; color: Theme.dim; font.pixelSize: 13; Layout.fillWidth: true }
    Pill { Repeater { model: [["auto", "system", "Like the system"], ["light", "sun", "Light app"], ["dark", "moon", "Dark app"]]; delegate: IconBtn { required property var modelData; glyph: modelData[1]; hint: modelData[2]; checked: Theme.look === modelData[0]; onClicked: Theme.look = modelData[0] } } } }
