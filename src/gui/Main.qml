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

                Rectangle {
                    id: modButton
                    objectName: "modButton"
                    width: 72; height: 30; radius: 4
                    color: modPopup.visible ? theme.accent : theme.lighterBackground
                    Text {
                        anchors.centerIn: parent
                        text: "mod ▾"
                        font.family: theme.fontFamily; font.pixelSize: 11
                        color: modPopup.visible ? theme.darkBackground : theme.foreground
                    }
                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        onClicked: modPopup.visible = !modPopup.visible
                    }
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

    // ---------------- modulation popup (matrix, not on the band face) -------
    // The modulation matrix: a global LFO and a per-band envelope follower,
    // each able to modulate a band's drive (+/-12 dB) and its dry/wet mix,
    // set per band here for the selected band. Double-click a band amount
    // knob (or the RATE knob) to return it to 0 / 1 Hz.
    Popup {
        id: modPopup
        objectName: "modPopup"
        closePolicy: Popup.CloseOnEscape
        x: 20
        y: 58
        width: Math.min(win.width - 40, 1040)
        padding: 10
        background: Rectangle {
            color: theme.darkBackground
            border.color: theme.muted
            radius: 4
        }
        contentItem: ColumnLayout {
            spacing: 6
            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                Text {
                    text: "MODULATION"
                    font.family: theme.fontFamily; font.pixelSize: 11
                    font.letterSpacing: 1.4; color: theme.muted
                }
                Text {
                    text: "band " + (sat.selected + 1) + " of " + sat.bandCount
                          + "  ·  amounts are −1..+1 (×12 dB drive, ×1.0 mix)"
                    font.family: theme.fontFamily; font.pixelSize: 11; color: theme.muted
                }
                Item { Layout.fillWidth: true }
                Text {
                    text: "double-click an amount knob to zero it"
                    elide: Text.ElideRight
                    font.family: theme.fontFamily; font.pixelSize: 10; color: theme.muted
                }
            }
            RowLayout {
                spacing: 4
                SelectorKnob {
                    objectName: "lfoShapeSelector"
                    options: ["SINE", "TRI", "SAW", "SQUARE"]
                    currentIndex: sat.lfoShape
                    label: "LFO SHAPE"
                    onSelected: function(i) { sat.setLfoShape(i) }
                }
                Knob {
                    objectName: "lfoRateKnob"
                    label: "LFO RATE"
                    from: 0.05; to: 20; logScale: true; decimals: 2
                    unit: "Hz"
                    value: sat.lfoRate
                    valueText: Math.abs(sat.lfoRate - 1.0) < 0.001 ? "1.00 Hz" : ""
                    onEdited: function(v) { sat.setLfoRate(v) }
                    onResetRequested: sat.setLfoRate(1.0)
                }
                Knob {
                    objectName: "efAttackKnob"
                    label: "EF ATTACK"
                    from: 0.5; to: 100; logScale: true; decimals: 1
                    unit: "ms"
                    value: sat.efAttackMs
                    valueText: Math.abs(sat.efAttackMs - 10.0) < 0.01 ? "10.0 ms" : ""
                    onEdited: function(v) { sat.setEfAttackMs(v) }
                    onResetRequested: sat.setEfAttackMs(10.0)
                }
                Knob {
                    objectName: "efReleaseKnob"
                    label: "EF RELEASE"
                    from: 1; to: 2000; logScale: true; decimals: 0
                    unit: "ms"
                    value: sat.efReleaseMs
                    valueText: Math.abs(sat.efReleaseMs - 150.0) < 0.5 ? "150 ms" : ""
                    onEdited: function(v) { sat.setEfReleaseMs(v) }
                    onResetRequested: sat.setEfReleaseMs(150.0)
                }
                Rectangle { width: 1; Layout.preferredHeight: 100; Layout.alignment: Qt.AlignVCenter; color: theme.muted; opacity: 0.5 }

                Knob {
                    objectName: "lfoAmtKnob"
                    label: "LFO → DRIVE"
                    from: -100; to: 100; decimals: 0
                    value: sat.selectedBand["lfo"] !== undefined ? sat.selectedBand["lfo"] * 100 : 0
                    valueText: (sat.selectedBand["lfo"] !== undefined && Math.abs(sat.selectedBand["lfo"]) < 0.005) ? "0" : ""
                    onEdited: function(v) { sat.setBandValue(sat.selected, "lfo", v / 100) }
                    onResetRequested: sat.setBandValue(sat.selected, "lfo", 0)
                }
                Knob {
                    objectName: "efAmtKnob"
                    label: "EF → DRIVE"
                    from: -100; to: 100; decimals: 0
                    value: sat.selectedBand["ef"] !== undefined ? sat.selectedBand["ef"] * 100 : 0
                    valueText: (sat.selectedBand["ef"] !== undefined && Math.abs(sat.selectedBand["ef"]) < 0.005) ? "0" : ""
                    onEdited: function(v) { sat.setBandValue(sat.selected, "ef", v / 100) }
                    onResetRequested: sat.setBandValue(sat.selected, "ef", 0)
                }
                Knob {
                    objectName: "lfoMixAmtKnob"
                    label: "LFO → MIX"
                    from: -100; to: 100; decimals: 0
                    value: sat.selectedBand["lfo_mix"] !== undefined ? sat.selectedBand["lfo_mix"] * 100 : 0
                    valueText: (sat.selectedBand["lfo_mix"] !== undefined && Math.abs(sat.selectedBand["lfo_mix"]) < 0.005) ? "0" : ""
                    onEdited: function(v) { sat.setBandValue(sat.selected, "lfo_mix", v / 100) }
                    onResetRequested: sat.setBandValue(sat.selected, "lfo_mix", 0)
                }
                Knob {
                    objectName: "efMixAmtKnob"
                    label: "EF → MIX"
                    from: -100; to: 100; decimals: 0
                    value: sat.selectedBand["ef_mix"] !== undefined ? sat.selectedBand["ef_mix"] * 100 : 0
                    valueText: (sat.selectedBand["ef_mix"] !== undefined && Math.abs(sat.selectedBand["ef_mix"]) < 0.005) ? "0" : ""
                    onEdited: function(v) { sat.setBandValue(sat.selected, "ef_mix", v / 100) }
                    onResetRequested: sat.setBandValue(sat.selected, "ef_mix", 0)
                }
                Item { Layout.fillWidth: true }
            }
            Text {
                text: "The LFO runs globally at its rate/shape; the envelope follower tracks each band's input level (attack/release above). "
                      + "Negative amounts invert the source. Click a band on the canvas to edit a different band's amounts."
                font.family: theme.fontFamily; font.pixelSize: 10; color: theme.muted
                wrapMode: Text.Wrap
                Layout.fillWidth: true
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
