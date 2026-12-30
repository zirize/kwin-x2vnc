// Loaded into KWin by the daemon, which fills in the constants. Tells the daemon when the pointer is pushed
// against the chosen edge or corner, and where it is on the desktop.
const BORDERS = [];    // KWin ElectricBorder numbers: 0 top, then clockwise to 7 top-left
const SIDE = "";       // the same place by name
const DELAY = 0;       // how long to wait after KWin's own delay, in ms
const HOTKEY = "";     // Qt key sequence, or empty

function report(how) {
    const p = workspace.cursorPos, d = workspace.virtualScreenGeometry;
    callDBus("net.zirize.x2vnc", "/x2vnc", "net.zirize.x2vnc", "EnterAt",
             [how, p.x, p.y, d.x, d.y, d.width, d.height].concat(...workspace.screens.map(function (s) {
                 return [s.geometry.x, s.geometry.y, s.geometry.width, s.geometry.height];
             })).join(" "));
}

function stillThere() {
    const p = workspace.cursorPos, near = 4;    // KWin pushes it back a little
    const d = workspace.screenAt(p).geometry;   // the desktop's own side may lie beyond a smaller screen
    return (!SIDE.includes("north") || p.y < d.y + near) && (!SIDE.includes("south") || p.y >= d.y + d.height - near)
        && (!SIDE.includes("west") || p.x < d.x + near) && (!SIDE.includes("east") || p.x >= d.x + d.width - near);
}

const timer = new QTimer();
timer.singleShot = true;
timer.interval = DELAY;
timer.timeout.connect(function () {
    if (stillThere()) {
        report("edge");
    }
});

for (const border of BORDERS) {
    registerScreenEdge(border, function () {
        if (!DELAY) {
            report("edge");
        } else if (!timer.active) {
            timer.start();
        }
    });
}
if (HOTKEY) {
    registerShortcut("x2vnc " + HOTKEY, "x2vnc: switch to the VNC desktop (" + HOTKEY + ")", HOTKEY,
                     function () { report("hotkey"); });
}
