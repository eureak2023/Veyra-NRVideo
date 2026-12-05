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

        function test_file_and_screen() {
            shell.show()
            shell.requestActivate()
            tryVerify(() => testWindowKeys.focused(shell))
            // Capture-card, PS5 and Xbox cards are not offered in this build.
            verify(!findChild(page, "home-source-capture"))
            verify(!findChild(page, "home-source-ps5"))
            verify(!findChild(page, "home-source-xbox"))
            const file = findChild(page, "home-source-file")
            const screen = findChild(page, "home-source-screen")
            verify(!!file && !!screen)
            verify(file.activeFocusOnTab && screen.activeFocusOnTab)
            file.forceActiveFocus()
            verify(testWindowKeys.press(Qt.Key_Space))
            compare(veyra.homeOpenAction, "file")
            screen.forceActiveFocus()
            verify(testWindowKeys.press(Qt.Key_Return))
            compare(veyra.homeOpenAction, "screen")
        }
    }
}
