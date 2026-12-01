import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// Tune by feel: set questions about what feels off, a trial profile made
// from the answers, timed rounds of play, and follow-up questions that
// nudge the trial a little less each time until it feels right.
Rectangle {
    id: root

    readonly property var coach: backend.coach
    readonly property string stage: coach.stage || "idle"
    property int minutes: 10
    readonly property var durations: [5, 10, 15]

    color: theme.card
    radius: theme.radius
    border.color: theme.border
    implicitHeight: column.implicitHeight + 32

    function clock(seconds) {
        return Math.floor(seconds / 60) + ":" + String(seconds % 60).padStart(2, "0")
    }

    component AccentButton: Button {
        id: accentButton
        focusPolicy: Qt.NoFocus
        Material.foreground: theme.accentForeground
        background: Rectangle {
            implicitHeight: 36
            radius: Math.min(4, theme.radius)
            color: !accentButton.enabled ? theme.border : accentButton.down ? Qt.darker(theme.accent, 1.2) : theme.accent
        }
    }

    // One answer to a question: picked ones wear the accent.
    component Choice: Button {
        id: choice
        property bool picked: false
        focusPolicy: Qt.NoFocus
        Material.foreground: picked ? theme.accentForeground : theme.text
        font.pixelSize: 13
        background: Rectangle {
            implicitHeight: 32
            radius: Math.min(4, theme.radius)
            color: choice.picked ? theme.accent : choice.hovered ? theme.hover : theme.raised
            border.color: choice.picked ? theme.accent : theme.line
        }
    }

    // A setting before and after, with the reason under it.
    component ChangeRow: ColumnLayout {
        property string label
        property string from
        property string to
        property string why
        Layout.fillWidth: true
        spacing: 2
        Label {
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            color: theme.text
            textFormat: Text.StyledText
            text: "<b>" + parent.label + "</b>  " + parent.from + " → " + parent.to
        }
        Label {
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            color: theme.muted
            font.pixelSize: 12
            text: parent.why
        }
    }

    ColumnLayout {
        id: column
        anchors.fill: parent
        anchors.margins: 16
        spacing: 12

        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            Label {
                text: qsTr("Tune by feel")
                font.pixelSize: 16
                font.weight: Font.DemiBold
                color: theme.text
            }
            InfoIcon {
                text: qsTr("Answer a few questions about what feels off. Deadzone makes a trial copy of your profile with small changes, you play a round, and it asks again. Each round the changes get smaller, until it feels right. Your normal profile stays as it is unless you keep the result.")
            }
            Label {
                visible: root.coach.round > 0
                text: root.stage === "playing" ? qsTr("Round %1").arg(root.coach.round)
                                               : root.coach.round === 1 ? qsTr("1 round played")
                                                                        : qsTr("%1 rounds played").arg(root.coach.round)
                color: theme.muted
                font.pixelSize: 13
            }
            Item { Layout.fillWidth: true }
            Button {
                visible: root.stage !== "idle"
                text: qsTr("Cancel and discard")
                flat: true
                focusPolicy: Qt.NoFocus
                Material.roundedScale: theme.radius
                // Before any round there is nothing to lose.
                onClicked: root.coach.round > 0 ? discardDialog.open() : backend.coachFinish("discard")
            }
        }

        // Not started.
        RowLayout {
            visible: root.stage === "idle"
            Layout.fillWidth: true
            spacing: 12
            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                color: theme.textSecondary
                text: qsTr("Something feel off, but not sure which setting it is? Answer a few questions and try what deadzone suggests. Or just play a round and let deadzone measure how you use your sticks and triggers.")
            }
            Button {
                text: qsTr("Just measure")
                flat: true
                focusPolicy: Qt.NoFocus
                Material.roundedScale: theme.radius
                onClicked: backend.coachMeasure()
            }
            AccentButton {
                text: qsTr("Tune by feel")
                onClicked: backend.coachStart()
            }
        }

        // What the round measured: changes to tick, and where the sticks went.
        ColumnLayout {
            id: measuredSection
            property bool showMaps: false
            visible: root.stage === "followup"
            Layout.fillWidth: true
            spacing: 6
            SectionLabel { text: qsTr("Measured this round") }
            Label {
                visible: (root.coach.measured || []).length === 0
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                color: theme.muted
                font.pixelSize: 12
                text: backend.sessionElapsed < 60
                      ? qsTr("That round was too short to measure. Play at least a minute next time.")
                      : qsTr("Nothing to change: your settings fit how you used the controller.")
            }
            Repeater {
                model: root.coach.measured || []
                delegate: RowLayout {
                    required property var modelData
                    required property int index
                    Layout.fillWidth: true
                    spacing: 4
                    CheckBox {
                        Layout.alignment: Qt.AlignTop
                        checked: modelData.picked === true
                        focusPolicy: Qt.NoFocus
                        onToggled: backend.coachPickMeasured(index, checked)
                    }
                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 2
                        Label {
                            Layout.fillWidth: true
                            wrapMode: Text.Wrap
                            color: theme.text
                            text: modelData.text
                        }
                        Label {
                            Layout.fillWidth: true
                            wrapMode: Text.Wrap
                            color: theme.muted
                            font.pixelSize: 12
                            text: modelData.why
                        }
                    }
                }
            }
            Label {
                visible: (root.coach.measured || []).length > 0
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                color: theme.faint
                font.pixelSize: 12
                text: qsTr("Ticked ones go into the trial for the next round, together with your answers above. Nothing changes your normal profile.")
            }
            Button {
                text: measuredSection.showMaps ? qsTr("Hide where the sticks went") : qsTr("Show where the sticks went")
                flat: true
                focusPolicy: Qt.NoFocus
                Material.roundedScale: theme.radius
                onClicked: measuredSection.showMaps = !measuredSection.showMaps
            }
            RowLayout {
                visible: measuredSection.showMaps
                spacing: 16
                Heatmap { leftStick: true; title: qsTr("Left stick") }
                Heatmap { leftStick: false; title: qsTr("Right stick") }
                Label {
                    Layout.fillWidth: true
                    Layout.alignment: Qt.AlignTop
                    wrapMode: Text.Wrap
                    color: theme.muted
                    font.pixelSize: 12
                    text: qsTr("Brighter means more time spent there during the round. The center, where the stick rests, is left out of the scale.")
                }
            }
        }

        // Saying it in your own words fills in the choices below.
        ColumnLayout {
            visible: root.stage === "intake" || root.stage === "followup"
            Layout.fillWidth: true
            spacing: 6
            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                color: theme.textSecondary
                text: root.stage === "intake"
                      ? qsTr("Describe what feels off in your own words, or pick from the choices below. What you write only fills in the choices; you can change them before going on.")
                      : qsTr("Say how the round felt in your own words, or pick from the choices below.")
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                TextField {
                    id: description
                    Layout.fillWidth: true
                    placeholderText: qsTr("e.g. turning feels twitchy halfway through the push, and I flip by accident")
                    selectByMouse: true
                    enabled: root.coach.thinking !== true
                    onAccepted: if (text.trim().length > 0) backend.coachDescribe(text)
                }
                Button {
                    text: root.coach.thinking === true ? qsTr("Reading…") : qsTr("Fill in the choices")
                    enabled: description.text.trim().length > 0 && root.coach.thinking !== true
                    flat: true
                    focusPolicy: Qt.NoFocus
                    Material.roundedScale: theme.radius
                    onClicked: backend.coachDescribe(description.text)
                }
            }
            Label {
                visible: (root.coach.understood || []).length > 0
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                color: theme.accent
                font.pixelSize: 12
                text: qsTr("Picked from what you wrote: %1").arg((root.coach.understood || []).join(", "))
            }
            Label {
                visible: (root.coach.missing || []).length > 0
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                color: theme.textSecondary
                font.pixelSize: 12
                text: qsTr("Still to pick yourself below: %1").arg((root.coach.missing || []).join("  ·  "))
            }
            Label {
                visible: (root.coach.note || "").length > 0
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                color: theme.muted
                font.pixelSize: 12
                text: root.coach.note || ""
            }
            RowLayout {
                spacing: 4
                CheckBox {
                    checked: root.coach.ollama === true
                    focusPolicy: Qt.NoFocus
                    onToggled: backend.setCoachOllama(checked)
                }
                Label {
                    text: qsTr("Understand it with Ollama")
                    color: theme.textSecondary
                    font.pixelSize: 13
                }
                InfoIcon {
                    text: qsTr("Off by default. When on, what you write goes to the Ollama model on this computer (%1), which only picks from the same choices. It loads when you press the button and unloads right after, so nothing stays in your graphics card's memory. Without it, a built-in reader picks the choices.").arg(root.coach.ollamaModel || "")
                }
            }
        }

        // Questions: the first set, or after a round.
        Repeater {
            model: root.stage === "intake" || root.stage === "followup" ? root.coach.questions : []
            delegate: ColumnLayout {
                id: q
                required property var modelData
                readonly property var answer: root.coach.answers[modelData.id]
                // A multi answer arrives as a string list, not a JS array.
                function picked() {
                    return answer === undefined ? [] : typeof answer === "string" ? [answer] : Array.from(answer)
                }
                function has(id) {
                    return picked().indexOf(id) >= 0
                }
                Layout.fillWidth: true
                spacing: 6
                Label {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    color: theme.text
                    font.weight: Font.Medium
                    text: q.modelData.text
                }
                Flow {
                    Layout.fillWidth: true
                    spacing: 6
                    Repeater {
                        model: q.modelData.options
                        delegate: Choice {
                            required property var modelData
                            text: modelData.label
                            picked: q.has(modelData.id)
                            onClicked: {
                                if (!q.modelData.multi) {
                                    backend.coachAnswer(q.modelData.id, modelData.id)
                                    return
                                }
                                let list = q.picked()
                                const at = list.indexOf(modelData.id)
                                if (at >= 0)
                                    list.splice(at, 1)
                                else
                                    list.push(modelData.id)
                                backend.coachAnswer(q.modelData.id, list)
                            }
                        }
                    }
                }
            }
        }
        RowLayout {
            visible: root.stage === "intake" || root.stage === "followup"
            spacing: 12
            AccentButton {
                text: root.stage === "intake" ? qsTr("Make my trial profile") : qsTr("Next")
                enabled: root.coach.complete === true && root.coach.thinking !== true
                onClicked: backend.coachSubmit()
            }
            Label {
                visible: root.coach.complete !== true
                text: qsTr("Answer each question to go on.")
                color: theme.faint
                font.pixelSize: 12
            }
        }

        // Ready: what changed, what to type into the game, and the round.
        ColumnLayout {
            visible: root.stage === "ready"
            Layout.fillWidth: true
            spacing: 10
            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                color: theme.textSecondary
                text: root.coach.reverted
                      ? qsTr("That round felt worse, so %1 went back to how it was and takes a smaller step instead.").arg(root.coach.trial)
                      : root.coach.round === 0 && root.coach.mode === "measure"
                        ? qsTr("%1 is selected, the same as %2 for now. Play a round and deadzone measures how you use your sticks and triggers; afterwards you choose what to change.").arg(root.coach.trial).arg(root.coach.base)
                        : qsTr("%1 is selected, with these changes. Your normal profile is untouched.").arg(root.coach.trial)
            }
            Repeater {
                model: root.coach.changes || []
                delegate: ChangeRow {
                    required property var modelData
                    label: modelData.label
                    from: modelData.from
                    to: modelData.to
                    why: modelData.why
                }
            }
            Label {
                visible: (root.coach.changes || []).length === 0 && !(root.coach.round === 0 && root.coach.mode === "measure")
                color: theme.muted
                text: qsTr("No change to deadzone's settings this round, only in the game.")
            }

            SectionLabel {
                visible: (root.coach.tips || []).length > 0
                text: qsTr("Change in Rocket League")
            }
            Repeater {
                model: root.coach.tips || []
                delegate: RowLayout {
                    required property var modelData
                    Layout.fillWidth: true
                    spacing: 12
                    ChangeRow {
                        label: modelData.label
                        from: modelData.from
                        to: modelData.to
                        why: modelData.why
                    }
                    Button {
                        text: modelData.done ? qsTr("Done ✓") : qsTr("I changed it")
                        enabled: !modelData.done
                        flat: true
                        focusPolicy: Qt.NoFocus
                        Material.roundedScale: theme.radius
                        onClicked: backend.coachConfirmTip(modelData.key)
                    }
                }
            }
            Label {
                visible: (root.coach.tips || []).length > 0
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                color: theme.faint
                font.pixelSize: 12
                text: qsTr("In Rocket League: Settings, Controls. Deadzone cannot change these itself.")
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 12
                Label {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    color: theme.textSecondary
                    text: qsTr("Start a round when you start playing. It ends by itself after the time you pick, when you stop it, or when Rocket League closes.")
                }
                Segmented {
                    options: root.durations.map(m => qsTr("%1 min").arg(m))
                    current: root.durations.indexOf(root.minutes)
                    onPicked: index => root.minutes = root.durations[index]
                }
                AccentButton {
                    text: qsTr("Start round")
                    enabled: backend.controllers.length > 0 && !backend.recording
                    onClicked: backend.coachBeginRound(root.minutes)
                }
            }
        }

        // Playing.
        RowLayout {
            visible: root.stage === "playing"
            Layout.fillWidth: true
            spacing: 12
            Rectangle { implicitWidth: 10; implicitHeight: 10; radius: 5; color: theme.accent }
            Label {
                text: qsTr("Round %1: %2 of %3. Play as you normally would.").arg(root.coach.round)
                      .arg(root.clock(backend.sessionElapsed)).arg(root.clock(backend.sessionDuration))
                color: theme.text
                font.features: { "tnum": 1 }
            }
            ProgressBar {
                Layout.fillWidth: true
                value: backend.sessionDuration > 0 ? backend.sessionElapsed / backend.sessionDuration : 0
            }
            Button {
                text: qsTr("Stop round")
                flat: true
                focusPolicy: Qt.NoFocus
                Material.roundedScale: theme.radius
                onClicked: backend.coachStopRound()
            }
        }

        Label {
            visible: root.stage === "done"
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            color: theme.text
            text: qsTr("Everything you picked feels right now. Keep the result?")
        }

        // Past tunes, newest first: each can come back as a profile.
        ColumnLayout {
            visible: root.stage === "idle" && backend.tuneHistory.length > 0
            Layout.fillWidth: true
            spacing: 6
            SectionLabel { text: qsTr("Past tunes") }
            Repeater {
                model: backend.tuneHistory
                delegate: ColumnLayout {
                    id: tune
                    required property var modelData
                    required property int index
                    property bool open: index === 0
                    Layout.fillWidth: true
                    spacing: 4
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8
                        Label {
                            Layout.fillWidth: true
                            elide: Text.ElideRight
                            color: theme.text
                            textFormat: Text.StyledText
                            text: "<b>" + tune.modelData.when + "</b>  " + tune.modelData.base + " · "
                                  + (tune.modelData.mode === "measure" ? qsTr("just measured") + " · " : "")
                                  + (tune.modelData.rounds === 1 ? qsTr("1 round") : qsTr("%1 rounds").arg(tune.modelData.rounds)) + " · "
                                  + (tune.modelData.how === "keep" ? qsTr("kept in %1").arg(tune.modelData.base)
                                     : tune.modelData.how === "new" ? qsTr("saved as its own profile") : qsTr("discarded"))
                        }
                        Button {
                            text: tune.open ? qsTr("Hide") : qsTr("Show")
                            flat: true
                            focusPolicy: Qt.NoFocus
                            Material.roundedScale: theme.radius
                            onClicked: tune.open = !tune.open
                        }
                    }
                    ColumnLayout {
                        visible: tune.open
                        Layout.fillWidth: true
                        Layout.leftMargin: 12
                        spacing: 4
                        Repeater {
                            model: tune.modelData.changes
                            delegate: Label {
                                required property var modelData
                                color: theme.textSecondary
                                font.pixelSize: 12
                                textFormat: Text.StyledText
                                text: "<b>" + modelData.label + "</b>  " + modelData.from + " → " + modelData.to
                            }
                        }
                        Label {
                            visible: tune.modelData.changes.length === 0
                            color: theme.muted
                            font.pixelSize: 12
                            text: qsTr("No change to deadzone's settings.")
                        }
                        Repeater {
                            model: tune.modelData.tips
                            delegate: Label {
                                required property var modelData
                                color: theme.textSecondary
                                font.pixelSize: 12
                                textFormat: Text.StyledText
                                text: qsTr("In Rocket League: <b>%1</b>  %2 → %3").arg(modelData.label).arg(modelData.from).arg(modelData.to)
                                      + (modelData.done ? "  ✓" : "")
                            }
                        }
                        RowLayout {
                            spacing: 4
                            Button {
                                visible: tune.modelData.hasAfter
                                text: qsTr("Save the result as a profile")
                                flat: true
                                focusPolicy: Qt.NoFocus
                                Material.roundedScale: theme.radius
                                onClicked: backend.restoreTune(tune.index, "after")
                            }
                            Button {
                                visible: tune.modelData.hasBefore && tune.modelData.how === "keep"
                                text: qsTr("Save the settings from before")
                                flat: true
                                focusPolicy: Qt.NoFocus
                                Material.roundedScale: theme.radius
                                onClicked: backend.restoreTune(tune.index, "before")
                            }
                            Button {
                                text: qsTr("Remove from history")
                                flat: true
                                focusPolicy: Qt.NoFocus
                                Material.roundedScale: theme.radius
                                onClicked: backend.deleteTune(tune.index)
                            }
                        }
                    }
                }
            }
        }

        // Keeping the result: after at least one round, or once it is done.
        RowLayout {
            visible: root.stage === "done" || (root.stage === "ready" && root.coach.round > 0)
            spacing: 8
            AccentButton {
                text: qsTr("Keep it in %1").arg(root.coach.base)
                onClicked: backend.coachFinish("keep")
            }
            Button {
                text: qsTr("Save as a new profile")
                flat: true
                focusPolicy: Qt.NoFocus
                Material.roundedScale: theme.radius
                onClicked: backend.coachFinish("new")
            }
        }
    }

    Dialog {
        id: discardDialog
        parent: Overlay.overlay
        anchors.centerIn: parent
        modal: true
        width: 440
        title: qsTr("Discard this tune?")
        Label {
            width: discardDialog.availableWidth
            wrapMode: Text.Wrap
            text: qsTr("The trial profile goes, and %1 stays as it was. The tune is still listed under Past tunes, so its settings can come back as a profile.").arg(root.coach.base || "")
        }
        standardButtons: Dialog.Cancel | Dialog.Discard
        onDiscarded: { backend.coachFinish("discard"); close() }
    }
}
