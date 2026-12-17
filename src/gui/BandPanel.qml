import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// Everything about the selected band, live: style, drive, mix, tone, level.
Rectangle {
    id: panel
    objectName: "bandPanel"
    color: theme.darkBackground
    border.color: theme.lighterBackground
    border.width: 1

    property var sat
    property var band: (sat && sat.selected >= 0) ? sat.selectedBand : ({})
    property bool hasBand: !!sat && sat.selected >= 0 && band !== undefined && band.index !== undefined

    function val(key) { return hasBand ? band[key] : 0 }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 10
        spacing: 8

        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            Text {
                text: panel.hasBand ? "BAND " + (panel.band.index + 1) : "NO BAND"
                font.family: theme.fontFamily
                font.pixelSize: 13
                color: panel.hasBand ? theme.brightForeground : theme.muted
            }
            ComboBox {
                id: styleBox
                objectName: "styleBox"
                Layout.preferredWidth: 190
                Layout.preferredHeight: 26
                model: panel.sat ? panel.sat.styleNames : []
                currentIndex: panel.hasBand ? panel.band.style : 0
                enabled: panel.hasBand
                font.family: theme.fontFamily
                font.pixelSize: 12
                background: Rectangle { color: theme.lighterBackground; radius: 3; border.color: theme.muted }
                contentItem: Text {
                    leftPadding: 8
                    verticalAlignment: Text.AlignVCenter
                    text: styleBox.displayText
                    font.family: theme.fontFamily; font.pixelSize: 12
                    color: theme.brightForeground
                }
                popup: Popup {
                    y: styleBox.height
                    width: styleBox.width
                    padding: 1
                    background: Rectangle { color: theme.darkBackground; border.color: theme.muted }
                    contentItem: ListView {
                        implicitHeight: Math.min(360, contentHeight)
                        clip: true
                        model: styleBox.delegateModel
                        currentIndex: styleBox.highlightedIndex
                        ScrollIndicator.vertical: ScrollIndicator {}
                    }
                }
                onActivated: function(i) {
                    if (panel.hasBand) panel.sat.setStyle(panel.band.index, i)
                }
            }
            Text {
                text: panel.hasBand && panel.sat ? panel.sat.descriptor(panel.band.style) : ""
                font.family: theme.fontFamily
                font.pixelSize: 11
                color: theme.muted
                elide: Text.ElideRight
                Layout.fillWidth: true
            }
            Rectangle {
                visible: panel.hasBand
                width: 56; height: 24; radius: 3
                color: panel.hasBand && panel.sat.solo === panel.band.index ? theme.yellow : "transparent"
                border.color: theme.muted
                Text { anchors.centerIn: parent; text: "solo"
                       font.family: theme.fontFamily; font.pixelSize: 11
                       color: panel.hasBand && panel.sat.solo === panel.band.index ? theme.darkBackground : theme.foreground }
                MouseArea { anchors.fill: parent; cursorShape: Qt.PointingHandCursor
                    onClicked: if (panel.hasBand) panel.sat.toggleSolo(panel.band.index) }
            }
            Rectangle {
                visible: panel.hasBand && panel.sat.bandCount > 1
                width: 62; height: 24; radius: 3
                color: "transparent"
                border.color: theme.red
                Text { anchors.centerIn: parent; text: "remove"
                       font.family: theme.fontFamily; font.pixelSize: 11; color: theme.red }
                MouseArea { anchors.fill: parent; cursorShape: Qt.PointingHandCursor
                    onClicked: if (panel.hasBand) panel.sat.removeBand(panel.band.index) }
            }
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 2
            visible: panel.hasBand

            Knob {
                objectName: "driveKnob"
                label: "Drive"; unit: "dB"
                from: 0; to: 36; decimals: 1
                value: panel.val("drive")
                onEdited: function(v) { panel.sat.setBandValue(panel.band.index, "drive", v) }
            }
            Knob {
                objectName: "mixKnob"
                label: "Mix"; unit: "%"
                from: 0; to: 100; decimals: 0
                value: panel.val("mix") * 100
                onEdited: function(v) { panel.sat.setBandValue(panel.band.index, "mix", v / 100) }
            }
            Knob {
                objectName: "feedbackKnob"
                label: "Feedback"; unit: "%"
                from: 0; to: 95; decimals: 0
                value: panel.val("feedback") * 100
                onEdited: function(v) { panel.sat.setBandValue(panel.band.index, "feedback", v / 100) }
            }
            Knob {
                objectName: "fbFreqKnob"
                label: "FB Freq"; unit: "Hz"
                from: 80; to: 8000; logScale: true; decimals: 0
                value: panel.val("fb_freq")
                onEdited: function(v) { panel.sat.setBandValue(panel.band.index, "fb_freq", v) }
            }
            Knob {
                objectName: "dynKnob"
                label: "Dynamics"; unit: "%"
                from: -100; to: 100; decimals: 0
                value: panel.val("dyn") * 100
                onEdited: function(v) { panel.sat.setBandValue(panel.band.index, "dyn", v / 100) }
            }
            Knob {
                objectName: "dynThreshKnob"
                label: "Dyn Thr"; unit: "dB"
                from: -60; to: 0; decimals: 1
                value: panel.val("dyn_thresh")
                onEdited: function(v) { panel.sat.setBandValue(panel.band.index, "dyn_thresh", v) }
            }
            Knob {
                objectName: "dynAttKnob"
                label: "Attack"; unit: "ms"
                from: 0.5; to: 100; logScale: true; decimals: 1
                value: panel.val("dyn_att")
                onEdited: function(v) { panel.sat.setBandValue(panel.band.index, "dyn_att", v) }
            }
            Knob {
                objectName: "dynRelKnob"
                label: "Release"; unit: "ms"
                from: 5; to: 2000; logScale: true; decimals: 0
                value: panel.val("dyn_rel")
                onEdited: function(v) { panel.sat.setBandValue(panel.band.index, "dyn_rel", v) }
            }
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 2
            visible: panel.hasBand

            Knob {
                objectName: "bassKnob"
                label: "Bass"; unit: "dB"
                from: -15; to: 15; decimals: 1
                value: panel.val("bass")
                onEdited: function(v) { panel.sat.setBandValue(panel.band.index, "bass", v) }
            }
            Knob {
                objectName: "midKnob"
                label: "Mid"; unit: "dB"
                from: -15; to: 15; decimals: 1
                value: panel.val("mid")
                onEdited: function(v) { panel.sat.setBandValue(panel.band.index, "mid", v) }
            }
            Knob {
                objectName: "trebleKnob"
                label: "Treble"; unit: "dB"
                from: -15; to: 15; decimals: 1
                value: panel.val("treble")
                onEdited: function(v) { panel.sat.setBandValue(panel.band.index, "treble", v) }
            }
            Knob {
                objectName: "presKnob"
                label: "Presence"; unit: "dB"
                from: -15; to: 15; decimals: 1
                value: panel.val("presence")
                onEdited: function(v) { panel.sat.setBandValue(panel.band.index, "presence", v) }
            }
            Knob {
                objectName: "levelKnob"
                label: "Level"; unit: "dB"
                from: -60; to: 18; decimals: 1
                value: panel.val("level")
                onEdited: function(v) { panel.sat.setBandValue(panel.band.index, "level", v) }
            }
            Item { Layout.fillWidth: true }
        }
        Item { Layout.fillHeight: true; visible: !panel.hasBand }
    }
}
