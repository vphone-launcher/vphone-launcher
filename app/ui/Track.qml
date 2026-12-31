import QtQuick
// How far something is, 0 to 1; below 0 nobody can tell, and it wanders.
Rectangle { id: track; property real part: -1; height: 6; implicitHeight: 6; radius: 3; color: Theme.hover; clip: true
    Rectangle { id: fill; height: 6; radius: 3; color: Theme.accent; width: track.part >= 0 ? track.width * track.part : track.width / 4; Behavior on width { NumberAnimation { duration: Theme.slow } } SequentialAnimation on x { running: track.visible && track.part < 0; loops: Animation.Infinite; onStopped: fill.x = 0; NumberAnimation { from: 0; to: track.width * 3 / 4; duration: 1400; easing.type: Easing.InOutQuad } NumberAnimation { to: 0; duration: 1400; easing.type: Easing.InOutQuad } } } }
