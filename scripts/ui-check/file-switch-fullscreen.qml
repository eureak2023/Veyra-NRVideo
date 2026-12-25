
    // ---- Next file in fullscreen: the last picture stays until the new file's first one ----
    // Run with four solid-colour clips in one folder and sample the screen from outside:
    // no third colour (black, the page background) may show between two clips.
    // VIDEO=<url of the first clip>  EFFECTS=true|false (true also tears the AI runtimes down)  STEP=<seconds per clip>
    Timer { interval: 150; running: true; repeat: true; onTriggered: veyra.logUi("uitest-tick", "") }
    Timer {
        interval: 1000; running: true; repeat: true
        property int ticks: 0
        onTriggered: {
            ++ticks
            if (ticks === 1) { if (@EFFECTS@) { veyra.nrEnabled = true; veyra.srEnabled = true } veyra.openUrl("@VIDEO@") }
            if (ticks === 5) root.toggleFullscreen()
            if ([1, 2, 3].some(n => ticks === 5 + n * @STEP@)) { veyra.logUi("uitest", "UITEST_NOTE switch " + ticks); veyra.playAdjacentTrack(1) }
            if (ticks === 5 + 4 * @STEP@) { root.toggleFullscreen(); veyra.logUi("uitest", "UITEST_DONE"); running = false }
        }
    }
