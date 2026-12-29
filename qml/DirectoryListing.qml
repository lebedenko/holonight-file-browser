pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls as Controls
import Holonight.Core
import Holonight.Controls

// Passive view. The consumer owns the cursor, selection, activation and key commands.
// Files replaces the delegate to retain its editing UI and line-number gutter.
ListView {
    id: root
    property var selectedPaths: []
    property SelectionSession selectionSession: null
    Connections {
        id: selection
        target: root.selectionSession
        // Each change invalidates the row bindings, even when the count stays the same.
        property int revision: 0
        function onChanged() {
            ++selection.revision;
        }
        function rowSelected(row: int, revision: int): bool {
            return root.selectionSession.isRowSelected(row);
        }
    }
    property string iconProvider: "image://icon/"
    signal cursorRequested(int row)
    signal activationRequested(int row)
    signal selectionToggled(int row)

    // Cursor ownership remains in the consumer. Geometry does not require a delegate
    // for every row; detailed listings have a uniform row pitch.
    property real navigationRowHeight: currentItem ? currentItem.height + spacing : HnMetrics.controlHeight(HnControlSize.Normal) + spacing
    function movementTarget(intent: var): int {
        return movement.target(currentIndex, intent, count, 1, height, navigationRowHeight);
    }
    HnNavigation {
        id: movement
    }

    clip: true
    Controls.ScrollBar.vertical: Controls.ScrollBar {}
    onCurrentIndexChanged: {
        if (currentIndex < 0)
            return;
        if (currentIndex === 0)
            positionViewAtBeginning();
        else if (currentIndex === count - 1)
            positionViewAtEnd();
        else
            positionViewAtIndex(currentIndex, ListView.Contain);
    }
    delegate: HnListDelegate {
        id: entry
        required property int index
        required property string name
        required property string path
        required property bool isDir
        required property string iconName
        required property bool statFailed
        required property string statError
        width: root.width
        currentItemSelects: false
        highlighted: root.selectionSession ? selection.rowSelected(index, selection.revision) : root.selectedPaths.indexOf(path) >= 0
        keyboardCursor: ListView.isCurrentItem && root.activeFocus && root.HnInputInteraction.keyboardInput
        title: name
        subtitle: statFailed ? statError : (isDir ? qsTr("Folder") : "")
        leadingContent: root.iconProvider.length > 0 ? fileIcon : null
        Component {
            id: fileIcon
            HnIcon {
                size: HnMetrics.controlHeight(HnControlSize.Compact)
                source: root.iconProvider + entry.iconName + (root.iconProvider === "image://icon/" ? "?revision=" + HnAppearance.revision : "")
                rendering: HnIcon.Original
            }
        }
        onClicked: root.cursorRequested(index)
        onDoubleClicked: root.activationRequested(index)
        onPressAndHold: root.selectionToggled(index)
    }
}
