import QtQuick
import QtQuick.Controls.Basic
ScrollBar { id: b; padding: 2; contentItem: Rectangle { implicitWidth: 6; radius: 3; color: Theme.dim; opacity: b.size < 1 ? (b.active ? 0.7 : 0.3) : 0 } background: null }
