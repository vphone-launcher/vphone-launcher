import QtQuick
import QtQuick.Shapes
// The website's pelican, cut off at the edges. Its eye is at (eyeX, eyeY), as parts of this box; ZOOM: points for each of the drawing's 1200.
Item { id: p; property real zoom: height / 760; property real eyeX: 0.5; property real eyeY: 0.4; clip: true
    component Part: ShapePath { id: q; property string d; strokeColor: "transparent"; PathSvg { path: q.d } }
    component Line: ShapePath { id: l; property string d; fillColor: "transparent"; strokeWidth: 9; capStyle: ShapePath.RoundCap; PathSvg { path: l.d } }
    Shape { x: p.width * p.eyeX - 466 * p.zoom; y: p.height * p.eyeY - 228 * p.zoom; width: 1; height: 1; preferredRendererType: Shape.CurveRenderer; transform: Scale { xScale: p.zoom; yScale: p.zoom }
        Part { fillColor: "#f08a1f"; d: "M452 196C560 150 800 62 1010 30C1040 26 1052 44 1030 58C900 128 660 236 500 292Z" }
        Part { fillColor: "#d96f12"; d: "M470 236C640 176 860 92 1034 34C1046 44 1040 52 1030 58C900 128 660 236 500 292Z" }
        Part { fillColor: "#ffffff"; d: "M-900 780C-700 640 -420 560 -200 510C-60 478 60 474 150 446C190 432 226 420 246 380C274 322 270 262 300 206C334 142 410 112 476 144C532 172 548 236 520 290C500 330 456 344 430 384C404 426 424 470 440 530C462 612 452 700 430 780Z" }
        Part { fillColor: "#d3e2ec"; d: "M246 380C236 470 300 540 330 610C352 664 350 720 342 780H430C452 700 462 612 440 530C424 470 404 426 430 384C400 420 380 470 352 480C300 492 262 440 246 380Z" }
        Part { fillColor: "#e7f0f5"; d: "M-900 780C-560 640 -240 560 0 530C120 516 200 530 236 566C290 616 300 690 280 780Z" }
        Part { fillColor: "#14233a"; d: "M-900 780C-560 690 -200 650 0 652C90 654 150 666 186 694C214 718 224 744 224 780Z" }
        Line { strokeColor: "#c3d6e2"; strokeWidth: 7; d: "M-220 604C-80 572 130 562 206 624M-240 640C-90 606 110 600 190 656" }
        Part { fillColor: "#ffffff"; d: "M330 160C290 130 240 130 206 152C246 152 270 172 288 200C262 192 236 198 218 214C258 216 290 236 312 250Z" }
        Part { fillColor: "#ffb52e"; d: "M430 300C470 292 500 292 520 300C640 420 860 470 1120 420C1150 416 1156 440 1130 452C1040 500 980 640 800 660C610 680 470 560 430 300Z" }
        Line { strokeColor: "#f0941c"; d: "M560 412C600 510 670 580 760 604M650 456C690 520 750 560 830 572M760 484C800 522 850 540 910 536" }
        Part { fillColor: "#f08a1f"; d: "M446 290C500 286 520 300 540 320C660 424 880 466 1124 418C1152 414 1160 438 1132 450C880 510 640 470 500 350Z" }
        Part { fillColor: "#ffd9a0"; d: "M424 196C460 172 510 186 526 226C532 262 512 296 476 300C446 300 424 276 418 246C414 224 414 206 424 196Z" }
        Part { fillColor: "#14233a"; d: "M449 228A17 17 0 1 0 483 228A17 17 0 1 0 449 228Z" }
        Part { fillColor: "#ffffff"; d: "M467 222A5 5 0 1 0 477 222A5 5 0 1 0 467 222Z" } } }
