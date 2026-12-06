import QtQuick
import QtQuick.Window
import QtTest
import VeyraTest 1.0

Item {
    id: fixture

    Window {
        id: shell
        width: 720
        height: 370
        property string shownPage: "home"
        property string leavingPage: ""
        property bool fullscreen: false
        property bool maximized: false

        Item {
            id: surface
            anchors.fill: parent
        }
        HomePage {
            id: page
            home: surface
            pageId: "home"
        }

        Shortcut {
            sequence: "Space"
            onActivated: veyra.homeOpenAction = "global"
        }
    }
    TestCase {
        name: "HomeSourceKeyboard"
        when: windowShown

        function cleanup() {
            shell.hide()
            if (fixture.Window.window) fixture.Window.window.requestActivate()
        }

        function test_file_only() {
            shell.show()
            shell.requestActivate()
            tryVerify(() => testWindowKeys.focused(shell))
            // Only video files: capture-card, PS5, Xbox, PC streaming and screen-capture
            // cards are not offered in this build.
            for (const act of ["capture", "ps5", "xbox", "moonlight", "screen"])
                verify(!findChild(page, "home-source-" + act), act)
            const file = findChild(page, "home-source-file")
            verify(!!file && file.activeFocusOnTab)
            file.forceActiveFocus()
            verify(testWindowKeys.press(Qt.Key_Space))
            compare(veyra.homeOpenAction, "file")
            veyra.homeOpenAction = ""
            verify(testWindowKeys.press(Qt.Key_Return))
            compare(veyra.homeOpenAction, "file")
        }
    }
}
