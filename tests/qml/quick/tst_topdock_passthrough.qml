import QtQuick
import QtTest
import Veyra
import VeyraTest 1.0

Item {
    width: 640
    height: 200

    // Minimal bridge mock so TopDock renders identically to Main.qml.
    property var veyra: QtObject {
        property bool exportRunning: false
        property bool running: true
        property bool captureRecovering: false
    }

    // Underlying control positioned directly behind TopDock's open capsule (y: 8..52).
    VSeg {
        id: behindSeg
        anchors.horizontalCenter: parent.horizontalCenter
        y: 14
        options: [
            { id: "list", label: "列表" },
            { id: "node", label: "节点" }
        ]
        current: "list"
        property int pickedCount: 0
        onPicked: id => { pickedCount++; current = id }
    }

    MouseArea {
        id: behindMouse
        anchors.horizontalCenter: parent.horizontalCenter
        y: 8
        width: 360
        height: 44
        property int clicks: 0
        onClicked: clicks++
    }

    TopDock {
        id: dock
        currentPage: "pro"
        opened: true
        pinned: true
        property string lastPage: ""
        property int minimizeCount: 0
        property int pinToggles: 0
        onRequestPage: p => lastPage = p
        onRequestMinimize: minimizeCount++
        onRequestTogglePin: pinToggles++
    }

    TestCase {
        name: "TopDockPassthrough"
        when: windowShown

        function init() {
            behindSeg.pickedCount = 0
            behindSeg.current = "list"
            behindMouse.clicks = 0
            dock.lastPage = ""
            dock.minimizeCount = 0
            dock.pinToggles = 0
            dock.opened = true
            dock.pinned = true
            wait(20)
        }

        function test_clicking_dock_buttons_does_not_leak_underneath() {
            // Wait for spring animation if any (test env typically instant or fast).
            tryVerify(() => Math.abs(dock.barY - 8) < 2, 1000)

            // Click center of the capsule (directly over behindSeg and behindMouse).
            const cx = dock.width / 2
            const cy = 30
            mouseClick(dock, cx, cy)
            compare(behindSeg.pickedCount, 0, "underlying VSeg must NOT receive click through TopDock")
            compare(behindMouse.clicks, 0, "underlying MouseArea must NOT receive click through TopDock")

            // Click every 16px across the capsule width over the underlying controls.
            for (let dx = -120; dx <= 120; dx += 16) {
                mouseClick(dock, cx + dx, cy)
            }
            compare(behindSeg.pickedCount, 0, "sweeping clicks across TopDock must never hit VSeg behind it")
            compare(behindMouse.clicks, 0, "sweeping clicks across TopDock must never hit MouseArea behind it")
            verify(dock.lastPage.length > 0 || dock.minimizeCount > 0, "TopDock own controls must still respond")
        }

        function test_pin_button_is_leftmost_and_toggles() {
            tryVerify(() => Math.abs(dock.barY - 8) < 2, 1000)
            const pin = findChild(dock, "dock-pin")
            verify(pin !== null, "the dock has a pin button")
            // Leftmost: no other dock control starts left of it.
            const pinX = pin.mapToItem(dock, 0, 0).x
            for (const name of ["window-min", "window-max", "window-close"]) {
                const other = findChild(dock, name)
                verify(other !== null && other.mapToItem(dock, 0, 0).x > pinX, name + " is right of the pin")
            }
            mouseClick(pin)
            compare(dock.pinToggles, 1, "a click on the pin asks to toggle the pinned dock")
            compare(dock.lastPage, "", "the pin does not change the page")
        }
    }
}
