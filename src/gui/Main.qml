import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Dialogs

ApplicationWindow {
    id: win
    width: 1160
    height: 820
    minimumWidth: 940
    minimumHeight: 700
    visible: true
    title: "hurusat — " + (sat.loadedPreset !== "" ? sat.loadedPreset : "custom")
    color: theme.background
    property var satRef: sat

    function fmtDb(v) { return (v > -95 ? v.toFixed(1) : "-inf") + " dB" }

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        // ---------------- header ----------------
        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 52
            color: theme.darkerBackground
            border.color: theme.lighterBackground
            border.width: 1

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 14
                anchors.rightMargin: 10
                spacing: 8

                Text {
                    text: "hurusat"
                    font.family: theme.pixelFontFamily
                    font.pixelSize: 20
                    color: theme.accent
                }

                Rectangle {
                    id: presetButton
                    objectName: "presetButton"
                    width: 150; height: 30; radius: 4
                    color: presetPopup.visible ? theme.accent : theme.lighterBackground
                    Text {
                        anchors.fill: parent
                        anchors.leftMargin: 10
                        verticalAlignment: Text.AlignVCenter
                        elide: Text.ElideRight
                        text: (sat.loadedPreset !== "" ? sat.loadedPreset : "custom") + "  ▾"
                        font.family: theme.fontFamily
                        font.pixelSize: 12
                        color: presetPopup.visible ? theme.darkBackground : theme.brightForeground
                    }
                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        onClicked: presetPopup.visible = !presetPopup.visible
                    }
                }

                Rectangle {
                    width: 54; height: 30; radius: 4
                    color: theme.lighterBackground
                    opacity: sat.canUndo ? 1 : 0.4
                    Text { anchors.centerIn: parent; text: "undo"; font.family: theme.fontFamily; font.pixelSize: 11; color: theme.foreground }
                    MouseArea { anchors.fill: parent; cursorShape: Qt.PointingHandCursor; onClicked: sat.undo() }
                }
                Rectangle {
                    width: 54; height: 30; radius: 4
                    color: theme.lighterBackground
                    opacity: sat.canRedo ? 1 : 0.4
                    Text { anchors.centerIn: parent; text: "redo"; font.family: theme.fontFamily; font.pixelSize: 11; color: theme.foreground }
                    MouseArea { anchors.fill: parent; cursorShape: Qt.PointingHandCursor; onClicked: sat.redo() }
                }
                Rectangle {
                    objectName: "addBandButton"
                    width: 62; height: 30; radius: 4
                    color: theme.lighterBackground
                    opacity: sat.bandCount < sat.maxBands ? 1 : 0.4
                    Text { anchors.centerIn: parent; text: "+ band"; font.family: theme.fontFamily; font.pixelSize: 11; color: theme.foreground }
                    MouseArea { anchors.fill: parent; cursorShape: Qt.PointingHandCursor
                        onClicked: if (sat.bandCount < sat.maxBands) sat.addBand() }
                }

                Item { Layout.fillWidth: true }

                Text { text: sat.bandCount + "/" + sat.maxBands + " bands"
                       font.family: theme.fontFamily; font.pixelSize: 11; color: theme.muted }

                Text { text: "HQ"; font.family: theme.fontFamily; font.pixelSize: 11; color: theme.muted }
                Repeater {
                    model: [1, 2, 4, 8]
                    Rectangle {
                        width: 34; height: 26; radius: 3
                        color: sat.oversample === modelData ? theme.accent : theme.lighterBackground
                        border.color: sat.oversample === modelData ? theme.accent : theme.muted
                        Text { anchors.centerIn: parent; text: modelData + "×"
                               font.family: theme.fontFamily; font.pixelSize: 11
                               color: sat.oversample === modelData ? theme.darkBackground : theme.foreground }
                        MouseArea { anchors.fill: parent; cursorShape: Qt.PointingHandCursor
                            onClicked: sat.setOversample(modelData) }
                    }
                }

                Text { text: "out"; font.family: theme.fontFamily; font.pixelSize: 11; color: theme.muted }
                Slider {
                    objectName: "outputSlider"
                    Layout.preferredWidth: 110
                    from: -24; to: 12; stepSize: 0.5
                    value: sat.outputDb
                    onMoved: sat.setOutput(value)
                }
                Text { text: (sat.outputDb >= 0 ? "+" : "") + sat.outputDb.toFixed(1) + " dB"
                       font.family: "monospace"; font.pixelSize: 11; color: theme.brightForeground
                       Layout.preferredWidth: 58 }
            }
        }

        // ---------------- canvas ----------------
        SatCanvas {
            id: canvas
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.margins: 8
            sat: win.satRef
        }

        // ---------------- band panel ----------------
        BandPanel {
            objectName: "bandPanel"
            Layout.fillWidth: true
            Layout.preferredHeight: 286
            Layout.leftMargin: 8
            Layout.rightMargin: 8
            Layout.bottomMargin: 6
            sat: win.satRef
        }

        // ---------------- footer ----------------
        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 66
            color: theme.darkerBackground
            ColumnLayout {
                anchors.fill: parent
                spacing: 0
                RowLayout {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 32
                    Layout.leftMargin: 12
                    Layout.rightMargin: 12
                    spacing: 8
                    Text { text: "in"; font.family: theme.fontFamily; font.pixelSize: 11; color: theme.muted }
                    ComboBox {
                        id: inputPicker
                        objectName: "inputPicker"
                        enabled: !sat.racked
                        opacity: sat.racked ? 0.45 : 1.0
                        Layout.preferredWidth: 250
                        model: sat.inputLabels
                        // The widget writes currentIndex itself on activation,
                        // which kills a plain `currentIndex:` binding — then a
                        // failed switch (or a change made from the CLI) could
                        // never be reflected back. A Binding object survives
                        // that write, so the picker keeps tracking the model.
                        Binding {
                            target: inputPicker
                            property: "currentIndex"
                            value: sat.inputIndex
                            restoreMode: Binding.RestoreNone
                        }
                        onActivated: sat.setInputIndex(currentIndex)
                        font.family: theme.fontFamily; font.pixelSize: 12
                        background: Rectangle { color: theme.lighterBackground; radius: 3; border.color: theme.muted }
                        contentItem: Text { leftPadding: 8; verticalAlignment: Text.AlignVCenter; text: inputPicker.displayText; font.family: theme.fontFamily; font.pixelSize: 12; color: theme.brightForeground; elide: Text.ElideRight }
                        popup: Popup { y: inputPicker.height; width: inputPicker.width; padding: 1
                            background: Rectangle { color: theme.darkBackground; border.color: theme.muted }
                            contentItem: ListView { implicitHeight: Math.min(360, contentHeight); clip: true; model: inputPicker.delegateModel; currentIndex: inputPicker.highlightedIndex; ScrollIndicator.vertical: ScrollIndicator {} } }
                    }
                    Text { text: "out"; font.family: theme.fontFamily; font.pixelSize: 11; color: theme.muted }
                    ComboBox {
                        id: outputPicker
                        objectName: "outputPicker"
                        enabled: !sat.racked
                        opacity: sat.racked ? 0.45 : 1.0
                        Layout.preferredWidth: 250
                        model: sat.outputLabels
                        Binding {
                            target: outputPicker
                            property: "currentIndex"
                            value: sat.outputIndex
                            restoreMode: Binding.RestoreNone
                        }
                        onActivated: sat.setOutputIndex(currentIndex)
                        font.family: theme.fontFamily; font.pixelSize: 12
                        background: Rectangle { color: theme.lighterBackground; radius: 3; border.color: theme.muted }
                        contentItem: Text { leftPadding: 8; verticalAlignment: Text.AlignVCenter; text: outputPicker.displayText; font.family: theme.fontFamily; font.pixelSize: 12; color: theme.brightForeground; elide: Text.ElideRight }
                        popup: Popup { y: outputPicker.height; width: outputPicker.width; padding: 1
                            background: Rectangle { color: theme.darkBackground; border.color: theme.muted }
                            contentItem: ListView { implicitHeight: Math.min(360, contentHeight); clip: true; model: outputPicker.delegateModel; currentIndex: outputPicker.highlightedIndex; ScrollIndicator.vertical: ScrollIndicator {} } }
                    }
                    Rectangle {
                        objectName: "devicesRefresh"
                        enabled: !sat.racked
                        opacity: sat.racked ? 0.45 : 1.0
                        width: 74; height: 24; radius: 3
                        color: theme.lighterBackground
                        Text { anchors.centerIn: parent; text: "refresh"; font.family: theme.fontFamily; font.pixelSize: 11; color: theme.foreground }
                        MouseArea { anchors.fill: parent; cursorShape: Qt.PointingHandCursor; onClicked: sat.refreshDevices() }
                    }
                    Item { Layout.fillWidth: true }
                }
                RowLayout {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 34
                    Layout.leftMargin: 12
                    Layout.rightMargin: 12
                    spacing: 12

                Rectangle {
                    id: chainButton
                    objectName: "chainButton"
                    width: 96; height: 24; radius: 3
                    color: sat.chainOn ? theme.accent : theme.lighterBackground
                    opacity: sat.chainBusy ? 0.6 : 1
                    Text { anchors.centerIn: parent
                           text: "chain: " + (sat.chainBusy ? "…" : (sat.chainOn ? "on" : "off"))
                           font.family: theme.fontFamily; font.pixelSize: 11
                           color: sat.chainOn ? theme.darkBackground : theme.foreground }
                    MouseArea { anchors.fill: parent; cursorShape: Qt.PointingHandCursor
                        onClicked: sat.toggleChain() }
                }
                Text {
                    visible: sat.racked
                    objectName: "rackHint"
                    text: "slot " + (sat.rackSlot + 1) + " — in/out follow the chain (routing is set in hururack)"
                    font.family: theme.fontFamily; font.pixelSize: 11
                    color: theme.yellow
                }
                Rectangle {
                    id: bypassButton
                    objectName: "bypassButton"
                    visible: sat.chainOn
                    width: 104; height: 24; radius: 3
                    color: sat.chainBypassed ? theme.yellow : theme.lighterBackground
                    opacity: sat.chainBusy ? 0.6 : 1
                    Text { anchors.centerIn: parent
                           text: "bypass: " + (sat.chainBypassed ? "on" : "off")
                           font.family: theme.fontFamily; font.pixelSize: 11
                           color: sat.chainBypassed ? theme.darkBackground : theme.foreground }
                    MouseArea { anchors.fill: parent; cursorShape: Qt.PointingHandCursor
                        onClicked: sat.toggleChainBypass() }
                }

                Rectangle {
                    id: playButton
                    objectName: "playButton"
                    width: 64; height: 24; radius: 3
                    color: sat.playing ? theme.green : theme.lighterBackground
                    opacity: sat.chainOn ? 0.4 : 1
                    Text { anchors.centerIn: parent
                           text: sat.playing ? "■ stop" : "▶ play"
                           font.family: theme.fontFamily; font.pixelSize: 11
                           color: sat.playing ? theme.darkBackground : theme.foreground }
                    MouseArea { anchors.fill: parent; cursorShape: Qt.PointingHandCursor; onClicked: sat.togglePlay() }
                }
                Rectangle {
                    width: 92; height: 24; radius: 3
                    color: theme.lighterBackground
                    Text { anchors.centerIn: parent; text: "open file…"
                           font.family: theme.fontFamily; font.pixelSize: 11; color: theme.foreground }
                    MouseArea { anchors.fill: parent; cursorShape: Qt.PointingHandCursor; onClicked: fileDialog.open() }
                }
                Text {
                    text: "source: " + sat.sourceLabel
                    font.family: theme.fontFamily; font.pixelSize: 11; color: theme.muted
                    elide: Text.ElideRight
                    Layout.maximumWidth: 220
                }
                Text {
                    text: (sat.engineRunning ? "● live" : "○ idle") + "   in " + win.fmtDb(sat.levelIn) + "   out " + win.fmtDb(sat.levelOut)
                    font.family: "monospace"; font.pixelSize: 11
                    color: sat.engineRunning ? theme.foreground : theme.muted
                }
                Item { Layout.fillWidth: true }
                Text {
                    id: statusText
                    text: sat.status !== "" ? sat.status
                        : "click a band to select · drag crossovers · pick a style · play to hear it"
                    elide: Text.ElideRight
                    font.family: theme.fontFamily; font.pixelSize: 11; color: theme.muted
                    Layout.maximumWidth: 520
                }
                }
            }
        }
    }

    // ---------------- preset popup ----------------
    Popup {
        id: presetPopup
        x: 150
        y: 56
        width: 300
        padding: 10
        background: Rectangle {
            color: theme.darkBackground
            border.color: theme.muted
            radius: 4
        }
        contentItem: ColumnLayout {
            spacing: 8
            Text { text: "PRESETS"; font.family: theme.fontFamily; font.pixelSize: 11; color: theme.muted }
            Flickable {
                Layout.fillWidth: true
                Layout.preferredHeight: Math.min(280, Math.max(40, presetList.contentHeight))
                contentHeight: presetList.height
                clip: true
                ListView {
                    id: presetList
                    width: parent.width
                    height: contentHeight
                    model: sat.presets
                    delegate: Rectangle {
                        width: presetList.width; height: 28; radius: 3
                        color: modelData === sat.loadedPreset ? theme.lighterBackground : "transparent"
                        Text {
                            anchors.left: parent.left; anchors.leftMargin: 8
                            anchors.verticalCenter: parent.verticalCenter
                            text: modelData
                            font.family: theme.fontFamily; font.pixelSize: 12
                            color: modelData === sat.loadedPreset ? theme.brightForeground : theme.foreground
                        }
                        MouseArea {
                            anchors.fill: parent
                            cursorShape: Qt.PointingHandCursor
                            onClicked: { sat.loadPreset(modelData); presetPopup.visible = false }
                        }
                    }
                }
            }
            RowLayout {
                spacing: 6
                TextField {
                    id: saveName
                    Layout.fillWidth: true
                    height: 28
                    placeholderText: "save as…"
                    font.family: theme.fontFamily
                    font.pixelSize: 12
                    color: theme.brightForeground
                    background: Rectangle { color: theme.lighterBackground; radius: 3; border.color: theme.muted }
                }
                Rectangle {
                    width: 70; height: 28; radius: 3
                    color: theme.accent
Text { anchors.centerIn: parent; text: "save"; font.family: theme.fontFamily; font.pixelSize: 12; color: theme.darkBackground }
                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        onClicked: {
                            if (saveName.text.trim() !== "") {
                                sat.savePreset(saveName.text)
                                saveName.text = ""
                                sat.reloadPresets()
                                presetPopup.visible = false
                            }
                        }
                    }
                }
            }
        }
    }

    FileDialog {
        id: fileDialog
        title: "Open audio file"
        nameFilters: ["Audio files (*.wav *.flac *.mp3 *.ogg *.opus *.m4a *.aiff)", "All files (*)"]
        onAccepted: sat.setSourceFile(selectedFile)
    }
}
