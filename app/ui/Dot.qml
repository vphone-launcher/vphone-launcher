import QtQuick
Rectangle { id: d; property bool lit: false; property bool busy: false; implicitWidth: 8; implicitHeight: 8; radius: 4; color: busy ? Theme.bill : lit ? Theme.good : "transparent"; border.width: lit || busy ? 0 : 1.5; border.color: Theme.dim
    SequentialAnimation on opacity { running: d.busy; loops: Animation.Infinite; onRunningChanged: if (!running) d.opacity = 1; NumberAnimation { to: 0.35; duration: 600 } NumberAnimation { to: 1; duration: 600 } } }
