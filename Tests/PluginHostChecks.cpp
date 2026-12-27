#include "PluginEditor.h"
#include "PluginProcessor.h"
#include <juce_audio_utils/juce_audio_utils.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <iostream>
#include <limits>
#include <ranges>

static void require(bool b, const char* message) {
    if (!b) {
        throw std::runtime_error(message);
    }
}

static void pump() {
    juce::MessageManager::getInstance()->runDispatchLoopUntil(40);
}

static void save(juce::Component& c, const juce::String& path) {
    juce::File f(path);
    f.getParentDirectory().createDirectory();
    f.deleteFile();
    juce::FileOutputStream out(f);
    require(out.openedOk(), "screenshot output could not be opened");
    require(juce::PNGImageFormat().writeImageToStream(
                c.createComponentSnapshot(c.getLocalBounds(), true, 2.0f), out),
            "capture failed");
}

// Returns the first component of the given type that matches, searching only visible children.
template <typename Type>
static Type* findVisible(juce::Component& component, const std::function<bool(const Type&)>& matches) {
    if (auto* typed = dynamic_cast<Type*>(&component); typed != nullptr && matches(*typed)) {
        return typed;
    }
    for (auto* child : component.getChildren()) {
        if (!child->isVisible()) {
            continue;
        }
        if (auto* found = findVisible<Type>(*child, matches)) {
            return found;
        }
    }
    return nullptr;
}

static bool hasVisibleLabel(juce::Component& component, const juce::String& text) {
    return findVisible<juce::Label>(component, [&text](const juce::Label& label) {
        return label.getText() == text && !label.getBounds().isEmpty();
    }) != nullptr;
}

static juce::Component* findById(juce::Component& component, const juce::String& id) {
    if (component.getComponentID() == id) {
        return &component;
    }
    for (auto* child : component.getChildren()) {
        if (auto* found = findById(*child, id)) {
            return found;
        }
    }
    return nullptr;
}

static juce::Slider* findSlider(juce::Component& component, const juce::String& title) {
    const auto& children = component.getChildren();
    const auto found = std::find_if(children.begin(), children.end(), [&title](auto* child) {
        auto* slider = dynamic_cast<juce::Slider*>(child);
        return slider != nullptr && slider->getTitle() == title;
    });
    if (found == children.end()) {
        return nullptr;
    }
    return dynamic_cast<juce::Slider*>(*found);
}

static juce::Label* valueBoxOf(juce::Slider& slider) {
    const auto& parts = slider.getChildren();
    const auto box = std::find_if(parts.begin(), parts.end(), [](auto* part) {
        return dynamic_cast<juce::Label*>(part) != nullptr;
    });
    require(box != parts.end(), "slider shows its value box");
    return dynamic_cast<juce::Label*>(*box);
}

// Names the first two visible children whose bounds overlap, or returns an empty string.
static juce::String overlappingChildren(juce::Component& parent) {
    const auto describe = [](juce::Component* component) {
        if (auto* label = dynamic_cast<juce::Label*>(component)) {
            return label->getText();
        }
        return component->getTitle() + component->getComponentID();
    };
    const auto& children = parent.getChildren();
    for (int first = 0; first < children.size(); ++first) {
        for (int second = first + 1; second < children.size(); ++second) {
            auto* a = children[first];
            auto* b = children[second];
            if (a->isVisible() && b->isVisible() && a->getBounds().intersects(b->getBounds())) {
                return describe(a) + " overlaps " + describe(b);
            }
        }
    }
    return {};
}

static bool isUnder36(const juce::Button& button) {
    return button.getHeight() < 36;
}

static int smallestDial(juce::Component& parent) {
    int smallest = std::numeric_limits<int>::max();
    for (auto* child : parent.getChildren()) {
        if (auto* slider = dynamic_cast<juce::Slider*>(child); slider != nullptr && slider->isVisible()) {
            smallest = juce::jmin(smallest, slider->getWidth(), slider->getHeight() - slider->getTextBoxHeight());
        }
    }
    return smallest;
}

static int changedPixels(const juce::Image& before, const juce::Image& after) {
    int changed = 0;
    for (int y = 0; y < before.getHeight(); ++y) {
        for (int x = 0; x < before.getWidth(); ++x) {
            changed += before.getPixelAt(x, y) != after.getPixelAt(x, y) ? 1 : 0;
        }
    }
    return changed;
}

// Records each area the editor asks to repaint.
struct RepaintRecorder final : juce::CachedComponentImage {
    juce::RectangleList<int> dirty;
    void paint(juce::Graphics&) override {}
    bool invalidateAll() override {
        dirty.add({ 0, 0, 1 << 16, 1 << 16 });
        return true;
    }
    bool invalidate(const juce::Rectangle<int>& area) override {
        dirty.add(area);
        return true;
    }
    void releaseResources() override {}
};

static void checkLayout(juce::Component& editor, const juce::String& when) {
    const auto overlap = overlappingChildren(editor);
    require(overlap.isEmpty(), (when + ": " + overlap).toRawUTF8());
    require(smallestDial(editor) >= 64, (when + ": every dial is at least 64 px").toRawUTF8());
    require(findVisible<juce::Button>(editor, isUnder36) == nullptr, (when + ": every button is at least 36 px tall").toRawUTF8());
    const auto clearance = [&editor](const juce::String& upperTitle, const juce::String& lowerName) {
        auto* upper = findSlider(editor, upperTitle);
        auto* lower = findVisible<juce::Label>(editor, [&lowerName](const juce::Label& label) { return label.getText() == lowerName; });
        require(upper != nullptr && lower != nullptr, "stacked knobs exist");
        return lower->getY() - editor.getLocalArea(upper, valueBoxOf(*upper)->getBounds()).getBottom();
    };
    require(clearance("Crossover", "Stereoize") >= 12 && clearance("Bass width", "Upper width") >= 12,
            (when + ": each stacked value sits clear of the next knob's name").toRawUTF8());
}

// Factory-default editor at the default window size. The host-check path below
// moves parameters before it saves, so the published preview uses this mode.
static int captureFactoryPreview(const juce::String& outPath) {
    BassSpaceProcessor processor;
    processor.setRateAndBufferSizeDetails(48000, 256);
    processor.prepareToPlay(48000, 256);
    require(processor.getCurrentProgram() == 0, "factory default program");
    require(std::abs(processor.currentFrequency() - 120.0f) < 0.001f, "factory crossover");
    require(std::abs(processor.currentWidth()) < 0.001f, "factory bass width");
    require(std::abs(processor.currentUpperWidth() - 100.0f) < 0.001f, "factory upper width");
    require(std::abs(processor.currentStereoize()) < 0.001f, "factory stereoize");
    require(std::abs(processor.parameters.getRawParameterValue("output_db")->load()) < 0.001f,
            "factory output");
    require(std::abs(processor.currentSubDrive()) < 0.001f, "factory sub drive");
    require(std::abs(processor.currentUpperTilt()) < 0.001f, "factory upper tilt");
    require(!processor.currentSoloLow(), "factory solo bass off");
    require(!processor.currentBypass(), "factory bypass off");
    std::unique_ptr<juce::AudioProcessorEditor> editor(processor.createEditor());
    require(editor != nullptr, "Editor creation failed");
    require(editor->getWidth() == BassSpaceProcessor::defaultEditorWidth
                && editor->getHeight() == BassSpaceProcessor::defaultEditorHeight,
            "editor size match");
    pump();
    save(*editor, outPath);
    std::cout << "factory preview saved to " << outPath << " ("
              << editor->getWidth() << "x" << editor->getHeight() << ")\n";
    return 0;
}

static void testMidiCc() {
    BassSpaceProcessor processor;
    require(processor.acceptsMidi(), "The effect must advertise MIDI input");
    juce::ValueTree root("OpenBassSpaceState");
    root.appendChild(processor.parameters.copyState(), nullptr);
    juce::ValueTree mappings("MidiCcMappings"), mapping("Mapping");
    mapping.setProperty("id", "upper_width", nullptr);
    mapping.setProperty("cc", 127, nullptr);
    mappings.appendChild(mapping, nullptr);
    root.appendChild(mappings, nullptr);
    juce::MemoryBlock state;
    juce::AudioProcessor::copyXmlToBinary(*root.createXml(), state);
    processor.setStateInformation(state.getData(), static_cast<int>(state.getSize()));
    juce::MemoryBlock saved;
    processor.getStateInformation(saved);
    const auto xml = juce::AudioProcessor::getXmlFromBinary(saved.getData(), static_cast<int>(saved.getSize()));
    const auto reloaded = juce::ValueTree::fromXml(*xml).getChildWithName("MidiCcMappings").getChild(0);
    require(reloaded.getProperty("id").toString() == "upper_width" && static_cast<int>(reloaded.getProperty("cc")) == 127,
            "A MIDI CC mapping must survive a session round trip");
    processor.prepareToPlay(48000, 128);
    juce::AudioBuffer<float> audio(2, 128);
    audio.clear();
    juce::MidiBuffer cc;
    cc.addEvent(juce::MidiMessage::controllerEvent(4, 127, 0), 64);
    processor.processBlock(audio, cc);
    require(std::abs(processor.currentUpperWidth()) < 0.01f, "MIDI CC does not reach the shaper");
    require(std::abs(processor.parameters.getRawParameterValue("upper_width")->load() - 100.0f) < 0.01f,
            "MIDI CC must preserve the host parameter value");

    BassSpaceEditor editor(processor);
    editor.refreshDisplay();
    auto* upperWidth = findSlider(editor, "Upper width");
    require(upperWidth != nullptr && std::abs(upperWidth->getValue()) < 0.01, "The control does not mirror MIDI");
    processor.midiCc.assignCc("upper_width", -1);
    editor.refreshDisplay();
    require(std::abs(upperWidth->getValue() - 100.0) < 0.01, "Clearing a MIDI assignment must restore the host display");

    auto* bypass = dynamic_cast<juce::Button*>(findById(editor, "bypassButton"));
    require(bypass != nullptr, "The host bypass is missing");
    struct StateListener final : juce::AudioProcessorListener {
        void audioProcessorParameterChanged(juce::AudioProcessor*, int, float) override {}
        void audioProcessorChanged(juce::AudioProcessor*, const ChangeDetails& change) override {
            stateChanges += change.nonParameterStateChanged ? 1 : 0;
        }
        int stateChanges = 0;
    } listener;
    processor.addListener(&listener);
    constexpr int cc23MenuItem = 10000 + 23 + 1;
    processor.midiCc.applyMenuItem("bypass", cc23MenuItem);
    processor.midiCc.applyMenuItem("bypass", cc23MenuItem);
    processor.removeListener(&listener);
    require(listener.stateChanges == 1, "A changed CC assignment must notify the host exactly once");
    cc.clear();
    cc.addEvent(juce::MidiMessage::controllerEvent(4, 23, 127), 64);
    processor.processBlock(audio, cc);
    editor.refreshDisplay();
    require(bypass->getToggleState(), "Host bypass does not mirror MIDI");
    bypass->setToggleState(false, juce::sendNotificationSync);
    editor.refreshDisplay();
    require(!bypass->getToggleState() && !processor.currentBypass(), "The bypass click must override MIDI when it returns to the host value");
}

int main(int argc, char** argv) {
    juce::ScopedJuceInitialiser_GUI gui;
    if (argc > 1 && juce::String(argv[1]) == "--preview") {
        const juce::String outPath = argc > 2 ? juce::String(argv[2]) : "docs/screenshots/preview.png";
        return captureFactoryPreview(outPath);
    }
    testMidiCc();
    BassSpaceProcessor p;
    p.setRateAndBufferSizeDetails(48000, 256);
    p.prepareToPlay(48000, 256);

    for (auto* parameter : p.getParameters()) {
        auto* floatParameter = dynamic_cast<juce::AudioParameterFloat*>(parameter);
        if (floatParameter == nullptr) {
            continue;
        }
        for (const float normalised : { 0.0f, 0.13f, 0.5f, 0.87f, 1.0f, parameter->getDefaultValue() }) {
            const auto text = parameter->getText(normalised, 0);
            const float parsed = parameter->getValueForText(text);
            const auto label = floatParameter->paramID + " reads back " + text;
            require(parameter->getText(parsed, 0) == text, label.toRawUTF8());
        }
        for (const float normalised : { 0.0f, 1.0f, parameter->getDefaultValue() }) {
            const float parsed = parameter->getValueForText(parameter->getText(normalised, 0));
            const auto label = floatParameter->paramID + " round-trips its range ends and default";
            require(std::abs(parsed - normalised) < 1.0e-4f, label.toRawUTF8());
        }
    }
    const auto typed = [&p](const char* id, const char* text) {
        auto* parameter = p.parameters.getParameter(id);
        return parameter->convertFrom0to1(parameter->getValueForText(text));
    };
    const auto shown = [&p](const char* id, float value) {
        auto* parameter = p.parameters.getParameter(id);
        return parameter->getText(parameter->convertTo0to1(value), 0);
    };
    require(std::abs(typed("stereoize", "50") - 50.0f) < 0.01f && std::abs(typed("stereoize", "50%") - 50.0f) < 0.01f,
            "percent controls read 50 and 50% as 50%");
    require(std::abs(typed("frequency", "0.12k") - 120.0f) < 0.01f
                && std::abs(typed("frequency", "0.08 kHz") - 80.0f) < 0.01f,
            "frequency reads k and kHz as thousands");
    require(std::abs(typed("output_db", "-6 dB") + 6.0f) < 0.01f && std::abs(typed("upper_tilt", "+3.5") - 3.5f) < 0.01f,
            "gain controls read signed numbers with or without dB");
    require(shown("output_db", 3.0f) == "+3.0 dB" && shown("output_db", -0.0001f) == "0.0 dB"
                && shown("upper_tilt", -2.5f) == "-2.5 dB",
            "gain shows one decimal, a plus on boosts and never -0.0 dB");
    require(shown("frequency", 120.0f) == "120 Hz" && shown("width", 55.0f) == "55%" && shown("sub_drive", 100.0f) == "+100%" && shown("sub_drive", -40.0f) == "-40%",
            "frequency and amounts show whole units");

    auto* outputDb = p.parameters.getParameter("output_db");
    require(outputDb != nullptr, "Output dB parameter missing");
    auto* upperWidthParam = p.parameters.getParameter("upper_width");
    auto* stereoizeParam = p.parameters.getParameter("stereoize");
    require(upperWidthParam != nullptr, "Upper-band width parameter missing");
    require(upperWidthParam->isAutomatable(), "Upper-band width parameter is automatable");
    require(std::abs(p.parameters.getRawParameterValue("upper_width")->load() - 100.0f) < 0.001f,
            "Upper-band width defaults to flat");
    require(stereoizeParam != nullptr, "Stereoize parameter missing");
    require(stereoizeParam->isAutomatable(), "Stereoize parameter is automatable");
    require(std::abs(p.parameters.getRawParameterValue("stereoize")->load()) < 0.001f,
            "Stereoize defaults off");
    require(outputDb->isAutomatable(), "Output dB parameter is automatable");
    require(std::abs(p.parameters.getRawParameterValue("output_db")->load()) < 0.001f,
            "Output dB defaults to unity");
    require(p.getTailLengthSeconds() >= 0.22, "The tail covers the crossover ring at 20 Hz");

    outputDb->setValueNotifyingHost(outputDb->convertTo0to1(-6.0f));
    upperWidthParam->setValueNotifyingHost(upperWidthParam->convertTo0to1(150.0f));
    stereoizeParam->setValueNotifyingHost(stereoizeParam->convertTo0to1(25.0f));
    juce::MemoryBlock savedState;
    p.getStateInformation(savedState);
    BassSpaceProcessor restored;
    restored.setStateInformation(savedState.getData(), static_cast<int>(savedState.getSize()));
    require(std::abs(restored.parameters.getRawParameterValue("output_db")->load() + 6.0f) < 0.01f,
            "Output dB is saved with the session");
    require(std::abs(restored.parameters.getRawParameterValue("upper_width")->load() - 150.0f) < 0.01f,
            "Upper-band width is saved with the session");
    require(std::abs(restored.parameters.getRawParameterValue("stereoize")->load() - 25.0f) < 0.01f,
            "Stereoize is saved with the session");
    {
        BassSpaceProcessor soloSaved, soloRestored;
        soloSaved.parameters.getParameter("solo_low")->setValueNotifyingHost(1.0f);
        juce::MemoryBlock soloState;
        soloSaved.getStateInformation(soloState);
        soloRestored.parameters.getParameter("solo_low")->setValueNotifyingHost(0.6f);
        soloRestored.setStateInformation(soloState.getData(), static_cast<int>(soloState.getSize()));
        require(soloRestored.parameters.getParameter("solo_low")->getValue() == 1.0f, "Session restore snaps a raw host bool");
    }

    auto legacyState = p.parameters.copyState();
    legacyState.removeChild(legacyState.getChildWithProperty("id", "upper_width"), nullptr);
    legacyState.removeChild(legacyState.getChildWithProperty("id", "stereoize"), nullptr);
    legacyState.removeChild(legacyState.getChildWithProperty("id", "sub_drive"), nullptr);
    legacyState.removeChild(legacyState.getChildWithProperty("id", "upper_tilt"), nullptr);
    legacyState.removeChild(legacyState.getChildWithProperty("id", "solo_low"), nullptr);
    legacyState.removeChild(legacyState.getChildWithProperty("id", "bypass"), nullptr);
    juce::MemoryBlock legacyStateData;
    juce::AudioProcessor::copyXmlToBinary(*legacyState.createXml(), legacyStateData);
    BassSpaceProcessor legacyRestored;
    legacyRestored.setStateInformation(legacyStateData.getData(), static_cast<int>(legacyStateData.getSize()));
    require(std::abs(legacyRestored.parameters.getRawParameterValue("upper_width")->load() - 100.0f) < 0.01f,
            "Legacy sessions default upper-band width to neutral");
    require(std::abs(legacyRestored.parameters.getRawParameterValue("stereoize")->load()) < 0.01f,
            "Legacy sessions default Stereoize off");
    require(std::abs(legacyRestored.parameters.getRawParameterValue("sub_drive")->load()) < 0.01f,
            "Legacy sessions default Sub Drive off");
    require(std::abs(legacyRestored.parameters.getRawParameterValue("upper_tilt")->load()) < 0.01f,
            "Legacy sessions default Upper Tilt flat");
    require(std::abs(legacyRestored.parameters.getRawParameterValue("solo_low")->load()) < 0.01f,
            "Legacy sessions default Solo Bass off");
    require(legacyRestored.getBypassParameter() != nullptr, "host bypass parameter is exposed");
    require(std::abs(legacyRestored.parameters.getRawParameterValue("bypass")->load()) < 0.01f,
            "Legacy sessions default Bypass off");

    const auto renderRms = [](float outputDbValue) {
        BassSpaceProcessor processor;
        processor.setRateAndBufferSizeDetails(48000, 512);
        processor.prepareToPlay(48000, 512);
        auto* parameter = processor.parameters.getParameter("output_db");
        require(parameter != nullptr, "Output dB parameter missing from render processor");
        parameter->setValueNotifyingHost(parameter->convertTo0to1(outputDbValue));

        juce::AudioBuffer<float> signal(2, 512);
        juce::MidiBuffer renderMidi;
        float sumSquares = 0.0f;
        for (int block = 0; block < 20; ++block) {
            for (int sample = 0; sample < signal.getNumSamples(); ++sample) {
                const auto position = static_cast<float>(block * signal.getNumSamples() + sample);
                const float value = 0.4f * std::sin(2.0f * 3.14159265f * 440.0f * position / 48000.0f);
                signal.setSample(0, sample, value);
                signal.setSample(1, sample, value);
            }
            processor.processBlock(signal, renderMidi);
            if (block == 19) {
                for (int sample = 0; sample < signal.getNumSamples(); ++sample) {
                    const float value = signal.getSample(0, sample);
                    sumSquares += value * value;
                }
            }
        }
        return std::sqrt(sumSquares / static_cast<float>(signal.getNumSamples()));
    };
    const float levelRatio = renderRms(-6.0f) / renderRms(0.0f);
    require(std::abs(levelRatio - 0.501187f) < 0.01f, "-6 dB output halves amplitude");

    BassSpaceProcessor stepProcessor;
    stepProcessor.setRateAndBufferSizeDetails(48000, 512);
    stepProcessor.prepareToPlay(48000, 512);
    auto* stepOutputDb = stepProcessor.parameters.getParameter("output_db");
    require(stepOutputDb != nullptr, "Output dB parameter missing from step processor");
    juce::AudioBuffer<float> steadySignal(2, 512);
    juce::MidiBuffer noMidi;
    for (int block = 0; block < 4; ++block) {
        steadySignal.clear();
        std::fill_n(steadySignal.getWritePointer(0), steadySignal.getNumSamples(), 0.1f);
        std::fill_n(steadySignal.getWritePointer(1), steadySignal.getNumSamples(), 0.1f);
        stepProcessor.processBlock(steadySignal, noMidi);
    }
    const float previousOutput = steadySignal.getSample(0, steadySignal.getNumSamples() - 1);
    stepOutputDb->setValueNotifyingHost(stepOutputDb->convertTo0to1(12.0f));
    steadySignal.clear();
    std::fill_n(steadySignal.getWritePointer(0), steadySignal.getNumSamples(), 0.1f);
    std::fill_n(steadySignal.getWritePointer(1), steadySignal.getNumSamples(), 0.1f);
    stepProcessor.processBlock(steadySignal, noMidi);
    require(std::abs(steadySignal.getSample(0, 0) - previousOutput) < 0.01f,
            "Output dB changes are smoothed");

    outputDb->setValueNotifyingHost(outputDb->convertTo0to1(0.0f));
    std::unique_ptr<juce::AudioProcessorEditor> editor(p.createEditor());
    pump();

    require(editor != nullptr, "Editor creation failed");
    require(editor->getWidth() == BassSpaceProcessor::defaultEditorWidth
                && editor->getHeight() == BassSpaceProcessor::defaultEditorHeight,
            "editor size match");
    require(editor->isResizable(), "editor is resizable");
    require(editor->getConstrainer() != nullptr && editor->getConstrainer()->getFixedAspectRatio() == 0.0,
            "editor has no fixed aspect ratio");
    auto* correlationReadout = dynamic_cast<juce::Label*>(findById(*editor, "correlationValue"));
    require(correlationReadout != nullptr && correlationReadout->getText() == "--"
                && correlationReadout->getFont().getHeight() <= 20.0f,
            "silence reads as -- in compact digits");
    require(findById(*editor, "undoButton") != nullptr, "undo button is visible");
    require(findById(*editor, "redoButton") != nullptr, "redo button is visible");
    require(findById(*editor, "compareA") != nullptr && findById(*editor, "compareB") != nullptr,
            "A/B buttons are visible");
    require(findById(*editor, "copyAtoB") != nullptr && findById(*editor, "copyBtoA") != nullptr,
            "A/B copy buttons are visible");
    require(findById(*editor, "bypassButton") != nullptr, "bypass button is visible");
    auto* presetButton = dynamic_cast<juce::Button*>(findById(*editor, "presetButton"));
    require(presetButton != nullptr && presetButton->getButtonText() == "Mono under 120 Hz *",
            "an edited factory preset shows its name and *");
    require(hasVisibleLabel(*editor, "Crossover"), "Crossover section label is visible");
    require(hasVisibleLabel(*editor, "Bass width"), "Bass width section label is visible");
    require(hasVisibleLabel(*editor, "Upper width"), "Upper-band width section label is visible");
    require(hasVisibleLabel(*editor, "Stereoize"), "Stereoize section label is visible");
    require(hasVisibleLabel(*editor, "Sub level"), "Sub level section label is visible");
    require(hasVisibleLabel(*editor, "Upper tilt"), "Upper tilt section label is visible");
    require(hasVisibleLabel(*editor, "Correlation"), "Correlation meter label is visible");
    require(hasVisibleLabel(*editor, "Output"), "Output section label is visible");
    require(hasVisibleLabel(*editor, "120 Hz"), "Crossover value includes frequency units");
    require(hasVisibleLabel(*editor, "0%"), "Stereo width value includes percent units");
    require(hasVisibleLabel(*editor, "0.0 dB"), "Output value includes decibel units");
    const auto& editorChildren = editor->getChildren();
    const bool everyDialTitled = std::all_of(editorChildren.begin(), editorChildren.end(), [&editor](auto* child) {
        auto* slider = dynamic_cast<juce::Slider*>(child);
        return slider == nullptr || (slider->getTitle().isNotEmpty() && hasVisibleLabel(*editor, slider->getTitle()));
    });
    require(everyDialTitled && findSlider(*editor, "Output") != nullptr, "each dial's title is its visible name");
    require(findVisible<juce::Button>(*editor, [](const juce::Button& button) { return button.getTitle().isEmpty(); }) == nullptr,
            "every button has a spoken title");
    require(findById(*editor, "compareA")->getTitle() == "Slot A" && findById(*editor, "copyAtoB")->getTitle() == "Copy A to B",
            "abbreviated buttons have spoken titles");
    checkLayout(*editor, "default size");
    editor->setSize(BassSpaceProcessor::minEditorWidth, BassSpaceProcessor::minEditorHeight);
    pump();
    checkLayout(*editor, "minimum size");
    require(presetButton->getWidth() >= 150, "minimum size keeps preset dropdown wide enough to clear its chevron");
    editor->setSize(BassSpaceProcessor::defaultEditorWidth, BassSpaceProcessor::defaultEditorHeight);
    pump();
    presetButton->triggerClick();
    pump();
    auto* browser = findById(*editor, "presetBrowser");
    require(browser != nullptr && browser->isVisible() && findVisible<juce::Button>(*browser, isUnder36) == nullptr,
            "the open preset browser keeps its buttons at least 36 px tall");
    presetButton->triggerClick();
    pump();

    struct Host : juce::AudioPlayHead {
        PositionInfo position;
        juce::Optional<PositionInfo> getPosition() const override { return position; }
    } host;
    p.setPlayHead(&host);
    juce::AudioBuffer<float> clockAudio(2, 256);
    juce::MidiBuffer clockMidi;
    clockAudio.clear();
    host.position.setIsPlaying(true);
    host.position.setBpm(140.0);
    host.position.setPpqPosition(-1.75);
    p.processBlock(clockAudio, clockMidi);
    require(std::abs(p.artworkPhase() - 0.25f) < 0.0001f, "SVG follows a negative host position");
    auto* stereoField = findById(*editor, "stereoField");
    require(stereoField != nullptr && !stereoField->getBounds().isEmpty(), "stereo field anchor is laid out");
    const auto onbeat = editor->createComponentSnapshot(stereoField->getBounds());
    host.position.setPpqPosition(22.875);
    p.processBlock(clockAudio, clockMidi);
    require(std::abs(p.artworkPhase() - 0.875f) < 0.0001f, "SVG follows a host seek");
    const auto offbeat = editor->createComponentSnapshot(stereoField->getBounds());
    require(changedPixels(onbeat, offbeat) > 30, "Native SVG pixels move with beat phase");
    host.position.setIsPlaying(false);
    host.position.setPpqPosition(0);
    p.processBlock(clockAudio, clockMidi);
    require(std::abs(p.artworkPhase() - 0.875f) < 0.0001f, "SVG holds phase when the host stops");
    p.setPlayHead(nullptr);
    p.processBlock(clockAudio, clockMidi);
    p.processBlock(clockAudio, clockMidi);
    require(p.artworkPhase() > 0.875f, "SVG advances on audio time without host transport");

    const juce::String outPath = argc > 1 ? juce::String(argv[1]) : "assets/native-ui.png";
    save(*editor, outPath);

    // Audio test: Verify collapse to mono for low frequencies when width is 0%
    p.parameters.getParameter(bass_space::params::kFrequency)->setValueNotifyingHost(
        p.parameters.getParameter(bass_space::params::kFrequency)->convertTo0to1(150.0f));
    p.parameters.getParameter(bass_space::params::kWidth)->setValueNotifyingHost(
        p.parameters.getParameter(bass_space::params::kWidth)->convertTo0to1(0.0f));

    juce::AudioBuffer<float> audio(2, 512);
    juce::MidiBuffer midi;

    // Run 6 blocks so the 60 Hz filter settles
    for (int block = 0; block < 6; ++block) {
        for (int i = 0; i < 512; ++i) {
            const float t = static_cast<float>(block * 512 + i) / 48000.0f;
            const float bassL = 0.5f * std::sin(2.0f * 3.14159f * 60.0f * t);
            const float bassR = -0.5f * std::sin(2.0f * 3.14159f * 60.0f * t); // pure out-of-phase low end
            audio.setSample(0, i, bassL);
            audio.setSample(1, i, bassR);
        }
        p.processBlock(audio, midi);
    }

    // After settling with 0% width, pure side low end is collapsed to mono (L - R == 0)
    float diffSum = 0.0f;
    for (int i = 0; i < 512; ++i) {
        diffSum += std::abs(audio.getSample(0, i) - audio.getSample(1, i));
    }
    const float avgDiff = diffSum / 512.0f;
    require(avgDiff < 0.05f, "Low end collapsed to mono");

    const auto renderUpperTone = [](float upperWidth, float stereoize, bool antiPhase) {
        BassSpaceProcessor processor;
        processor.prepareToPlay(48000, 512);
        auto setParameter = [&processor](const char* id, float value) {
            auto* parameter = processor.parameters.getParameter(id);
            require(parameter != nullptr, "Commercial stereo parameter missing");
            parameter->setValueNotifyingHost(parameter->convertTo0to1(value));
        };
        setParameter("frequency", 150.0f);
        setParameter("width", 100.0f);
        setParameter("upper_width", upperWidth);
        setParameter("stereoize", stereoize);
        juce::AudioBuffer<float> signal(2, 512);
        juce::MidiBuffer renderMidi;
        for (int block = 0; block < 8; ++block) {
            for (int sample = 0; sample < signal.getNumSamples(); ++sample) {
                const float value = 0.5f * std::sin(2.0f * 3.14159265f * 5000.0f
                    * static_cast<float>(block * signal.getNumSamples() + sample) / 48000.0f);
                signal.setSample(0, sample, value);
                signal.setSample(1, sample, antiPhase ? -value : value);
            }
            processor.processBlock(signal, renderMidi);
        }
        float differenceEnergy = 0.0f;
        float monoEnergy = 0.0f;
        for (int sample = 0; sample < signal.getNumSamples(); ++sample) {
            const float leftValue = signal.getSample(0, sample);
            const float rightValue = signal.getSample(1, sample);
            const float difference = leftValue - rightValue;
            const float mono = 0.5f * (leftValue + rightValue);
            differenceEnergy += difference * difference;
            monoEnergy += mono * mono;
        }
        const float count = static_cast<float>(signal.getNumSamples());
        return std::array<float, 2>{std::sqrt(differenceEnergy / count), std::sqrt(monoEnergy / count)};
    };
    require(renderUpperTone(0.0f, 0.0f, true)[0] < 0.02f,
            "Upper-band width collapses only the high-frequency side signal");
    require(renderUpperTone(200.0f, 0.0f, true)[0] > 0.65f,
            "Upper-band width can preserve and expand high-frequency stereo content");
    const auto upperMono = renderUpperTone(100.0f, 0.0f, false);
    const auto stereoizedMono = renderUpperTone(100.0f, 100.0f, false);
    require(stereoizedMono[0] > 0.05f, "Stereoize creates upper-band width from a mono source");
    require(std::abs(stereoizedMono[1] - upperMono[1]) < 0.02f,
            "Stereoize keeps the mono fold of upper-band content stable");

    BassSpaceProcessor correlationProcessor;
    correlationProcessor.prepareToPlay(48000, 512);
    juce::AudioBuffer<float> antiPhaseAudio(2, 512);
    juce::MidiBuffer correlationMidi;
    for (int block = 0; block < 8; ++block) {
        for (int sample = 0; sample < antiPhaseAudio.getNumSamples(); ++sample) {
            const float value = 0.5f * std::sin(2.0f * 3.14159265f * 5000.0f
                * static_cast<float>(block * antiPhaseAudio.getNumSamples() + sample) / 48000.0f);
            antiPhaseAudio.setSample(0, sample, value);
            antiPhaseAudio.setSample(1, sample, -value);
        }
        correlationProcessor.processBlock(antiPhaseAudio, correlationMidi);
    }
    std::unique_ptr<juce::AudioProcessorEditor> correlationEditor(correlationProcessor.createEditor());
    pump();
    require(hasVisibleLabel(*correlationEditor, "-1.00"),
            "Correlation meter reports an out-of-phase stereo signal");
    auto* fullReadout = dynamic_cast<juce::Label*>(findById(*correlationEditor, "correlationValue"));
    auto* bassReadout = dynamic_cast<juce::Label*>(findById(*correlationEditor, "bassCorrelationValue"));
    require(bassReadout != nullptr && bassReadout->getText() == "--", "the bass band reads -- when it carries no signal");
    const auto belowZeroColour = fullReadout->findColour(juce::Label::textColourId);
    correlationEditor.reset();
    for (int block = 0; block < 150; ++block) {
        for (int sample = 0; sample < antiPhaseAudio.getNumSamples(); ++sample) {
            const float value = 0.5f * std::sin(2.0f * 3.14159265f * 5000.0f * static_cast<float>(sample) / 48000.0f);
            antiPhaseAudio.setSample(0, sample, value);
            antiPhaseAudio.setSample(1, sample, value);
        }
        correlationProcessor.processBlock(antiPhaseAudio, correlationMidi);
    }
    correlationEditor.reset(correlationProcessor.createEditor());
    fullReadout = dynamic_cast<juce::Label*>(findById(*correlationEditor, "correlationValue"));
    require(fullReadout->getText() == "+1.00" && fullReadout->findColour(juce::Label::textColourId) != belowZeroColour,
            "an in-phase reading changes the readout colour away from the below-zero amber");

    // Audio test: Verify mono input processing (DAW mono track)
    juce::AudioBuffer<float> monoAudio(1, 256);
    for (int i = 0; i < 256; ++i) {
        monoAudio.setSample(0, i, 0.4f);
    }
    p.processBlock(monoAudio, midi);
    for (int i = 0; i < 256; ++i) {
        require(std::isfinite(monoAudio.getSample(0, i)), "Mono output is finite");
    }

    // Audio test: Zero-channel/zero-sample safety and large-block slice safety
    juce::AudioBuffer<float> emptyAudio(0, 0);
    p.processBlock(emptyAudio, midi);
    juce::AudioBuffer<float> largeAudio(2, 8192);
    largeAudio.clear();
    p.processBlock(largeAudio, midi);

    // Enhancements test: Sub Drive, Upper Tilt, and Solo Bass
    {
        analog_master::core::StereoFieldShaper shaper;
        shaper.prepare(48000.0);
        shaper.setCrossoverFrequency(150.0);
        shaper.setWidth(0.0f);
        shaper.setSubDrive(0.8f);
        float outL = 0.0f, outR = 0.0f;
        for (int i = 0; i < 512; ++i) {
            const float in = 0.6f * std::sin(2.0f * 3.14159265f * 60.0f * static_cast<float>(i) / 48000.0f);
            shaper.processSample(in, in, outL, outR);
        }
        require(std::abs(outL - outR) < 1e-6f, "Sub drive remains 100% mono-locked");

        shaper.setSoloLow(true);
        float highEnergy = 0.0f;
        for (int i = 0; i < 1024; ++i) {
            const float in = 0.5f * std::sin(2.0f * 3.14159265f * 6000.0f * static_cast<float>(i) / 48000.0f);
            shaper.processSample(in, in, outL, outR);
            if (i >= 512) {
                highEnergy += outL * outL;
            }
        }
        require(highEnergy < 0.001f, "Solo Bass isolates the low band and rejects 6 kHz");

        shaper.setSoloLow(false);
        shaper.setUpperTiltDb(6.0f);
        float boostedEnergy = 0.0f;
        for (int i = 0; i < 1024; ++i) {
            const float in = 0.3f * std::sin(2.0f * 3.14159265f * 8000.0f * static_cast<float>(i) / 48000.0f);
            shaper.processSample(in, in, outL, outR);
            if (i >= 512) {
                boostedEnergy += outL * outL;
            }
        }
        shaper.setUpperTiltDb(-6.0f);
        float cutEnergy = 0.0f;
        for (int i = 0; i < 1024; ++i) {
            const float in = 0.3f * std::sin(2.0f * 3.14159265f * 8000.0f * static_cast<float>(i) / 48000.0f);
            shaper.processSample(in, in, outL, outR);
            if (i >= 512) {
                cutEnergy += outL * outL;
            }
        }
        require(boostedEnergy > cutEnergy * 4.0f, "Upper tilt boosts and attenuates high-band air");
    }

    // Processor ceiling guard + selectable LR8 / Elliptical parameter checks
    {
        BassSpaceProcessor hotProc;
        hotProc.setRateAndBufferSizeDetails(48000, 512);
        hotProc.prepareToPlay(48000, 512);
        auto* slopeParam = hotProc.parameters.getParameter("slope");
        auto* ellipticalParam = hotProc.parameters.getParameter("elliptical");
        require(slopeParam != nullptr && slopeParam->isAutomatable(), "LR8 slope parameter is exposed and automatable");
        require(ellipticalParam != nullptr && ellipticalParam->isAutomatable(), "Elliptical mode parameter is exposed and automatable");

        auto setHotParam = [&hotProc](const char* id, float plainValue) {
            auto* param = hotProc.parameters.getParameter(id);
            require(param != nullptr, "Hot test parameter missing");
            param->setValueNotifyingHost(param->convertTo0to1(plainValue));
        };
        setHotParam("upper_width", 200.0f);
        setHotParam("stereoize", 100.0f);
        setHotParam("upper_tilt", 6.0f);
        setHotParam("sub_drive", 80.0f);
        setHotParam("output_db", 12.0f);

        juce::AudioBuffer<float> hotAudio(2, 512);
        juce::MidiBuffer hotMidi;
        float maxOutPeak = 0.0f;
        for (int block = 0; block < 8; ++block) {
            for (int sample = 0; sample < 512; ++sample) {
                const float t = static_cast<float>(block * 512 + sample) / 48000.0f;
                const float mid = 0.55f * std::sin(2.0f * 3.14159265f * 95.0f * t)
                                + 0.45f * std::sin(2.0f * 3.14159265f * 5500.0f * t);
                const float side = 0.45f * std::sin(2.0f * 3.14159265f * 3800.0f * t + 0.5f);
                hotAudio.setSample(0, sample, mid + side);
                hotAudio.setSample(1, sample, mid - side);
            }
            hotProc.processBlock(hotAudio, hotMidi);
            for (int sample = 0; sample < 512; ++sample) {
                maxOutPeak = std::max({ maxOutPeak,
                                        std::abs(hotAudio.getSample(0, sample)),
                                        std::abs(hotAudio.getSample(1, sample)) });
            }
        }
        require(maxOutPeak <= 0.989f, "Processor ceiling guard caps hot boosted output at -0.1 dBFS");

        BassSpaceProcessor trimProc;
        trimProc.setRateAndBufferSizeDetails(48000, 512);
        trimProc.prepareToPlay(48000, 512);
        auto* trimParam = trimProc.parameters.getParameter("output_db");
        trimParam->setValueNotifyingHost(trimParam->convertTo0to1(-6.0f));
        float trimPeak = 0.0f;
        for (int block = 0; block < 16; ++block) {
            for (int sample = 0; sample < 512; ++sample) {
                const float s = 1.4125f * std::sin(2.0f * 3.14159265f * 1000.0f * static_cast<float>(block * 512 + sample) / 48000.0f);
                hotAudio.setSample(0, sample, s);
                hotAudio.setSample(1, sample, s);
            }
            trimProc.processBlock(hotAudio, hotMidi);
            if (block >= 8)
                trimPeak = std::max({ trimPeak, hotAudio.getMagnitude(0, 0, 512), hotAudio.getMagnitude(1, 0, 512) });
        }
        std::cout << "Output -6 dB peak for a +3 dBFS sine: " << trimPeak << "\n";
        require(std::abs(trimPeak - 0.708f) < 0.01f, "Output trims before the ceiling guard, so a cut opens headroom");

        // Verify Elliptical parameter routes zero-phase Mid through BassSpaceProcessor
        BassSpaceProcessor ellipProc;
        ellipProc.setRateAndBufferSizeDetails(48000, 512);
        ellipProc.prepareToPlay(48000, 512);
        ellipProc.parameters.getParameter("elliptical")->setValueNotifyingHost(1.0f);
        ellipProc.parameters.getParameter("slope")->setValueNotifyingHost(1.0f);
        juce::AudioBuffer<float> ellipAudio(2, 512);
        for (int block = 0; block < 6; ++block) {
            for (int sample = 0; sample < 512; ++sample) {
                const float t = static_cast<float>(block * 512 + sample) / 48000.0f;
                const float kickMid = 0.35f * std::sin(2.0f * 3.14159265f * 120.0f * t);
                const float subSide = 0.35f * std::sin(2.0f * 3.14159265f * 60.0f * t);
                ellipAudio.setSample(0, sample, kickMid + subSide);
                ellipAudio.setSample(1, sample, kickMid - subSide);
            }
            ellipProc.processBlock(ellipAudio, hotMidi);
        }
        float midErr = 0.0f;
        float sideRes = 0.0f;
        for (int sample = 0; sample < 512; ++sample) {
            const float t = static_cast<float>(5 * 512 + sample) / 48000.0f;
            const float expectedMid = 0.35f * std::sin(2.0f * 3.14159265f * 120.0f * t);
            const float actualMid = 0.5f * (ellipAudio.getSample(0, sample) + ellipAudio.getSample(1, sample));
            const float actualSide = 0.5f * (ellipAudio.getSample(0, sample) - ellipAudio.getSample(1, sample));
            midErr = std::max(midErr, std::abs(actualMid - expectedMid));
            sideRes = std::max(sideRes, std::abs(actualSide));
        }
        require(midErr < 1e-4f, "Processor Elliptical mode keeps Mid phase-linear");
        require(sideRes < 0.005f, "Processor LR8 slope rejects 60 Hz Side below 120 Hz by > 48 dB");
    }

    editor->setSize(320, 180);
    require(editor->getWidth() >= BassSpaceProcessor::minEditorWidth
                && editor->getHeight() >= BassSpaceProcessor::minEditorHeight,
            "editor enforces a readable minimum size");
    checkLayout(*editor, "minimum size");
    editor->setSize(980, 700);
    require(editor->getWidth() == 980 && editor->getHeight() == 700, "editor accepts a free resize");

    {
        BassSpaceProcessor suite;
        suite.setRateAndBufferSizeDetails(48000, 512);
        suite.prepareToPlay(48000, 512);
        require(suite.getBypassParameter() != nullptr, "getBypassParameter is wired");
        require(suite.getBypassParameter() == suite.parameters.getParameter("bypass"),
                "bypass parameter is the host bypass");
        require(suite.getNumPrograms() == 9, "factory program count");
        const char* names[] = { "Mono under 120 Hz", "Mono under 80 Hz", "Mono under 200 Hz", "Flat",
                                "Wide upper only", "Stereoize", "Solo bass", "Sub punch", "Air tilt" };
        for (int i = 0; i < suite.getNumPrograms(); ++i) {
            require(suite.getProgramName(i) == names[i], "factory program name");
        }
        require(suite.getCurrentProgram() == 0, "default program is mono under 120 Hz");

        suite.setCurrentProgram(1);
        require(suite.getCurrentProgram() == 1, "current program follows the host");
        require(std::abs(suite.currentFrequency() - 80.0f) < 0.25f, "mono under 80 Hz sets the crossover");
        require(std::abs(suite.currentWidth()) < 0.25f, "mono under 80 Hz centers the bass");
        suite.setCurrentProgram(3);
        require(std::abs(suite.currentWidth() - 100.0f) < 0.25f, "Flat leaves bass width unchanged");
        suite.setCurrentProgram(4);
        require(std::abs(suite.currentUpperWidth() - 180.0f) < 0.25f, "Wide upper only widens the top band");
        require(std::abs(suite.currentWidth()) < 0.25f, "Wide upper only keeps the bass mono");
        suite.setCurrentProgram(6);
        require(suite.currentSoloLow(), "Solo bass program enables solo");
        require(suite.canUndo(), "loading a program is undoable");
        suite.undo();
        require(std::abs(suite.currentUpperWidth() - 180.0f) < 0.25f, "undo restores the previous program");
        require(!suite.currentSoloLow(), "undo clears Solo bass");
        suite.redo();
        require(suite.currentSoloLow(), "redo returns to Solo bass");

        auto* width = suite.parameters.getParameter("width");
        require(width != nullptr, "width parameter exists");
        width->beginChangeGesture();
        width->setValueNotifyingHost(width->convertTo0to1(40.0f));
        width->setValueNotifyingHost(width->convertTo0to1(80.0f));
        width->endChangeGesture();
        require(std::abs(suite.currentWidth() - 80.0f) < 0.25f, "gesture applies the final width");
        width->beginChangeGesture();
        width->setValueNotifyingHost(width->convertTo0to1(20.0f));
        width->endChangeGesture();
        suite.undo();
        require(std::abs(suite.currentWidth() - 80.0f) < 0.25f, "one undo reverts one gesture, not the samples inside it");
        suite.undo();
        require(std::abs(suite.currentWidth()) < 0.25f, "second undo restores the program width");

        width->beginChangeGesture();
        width->setValueNotifyingHost(width->convertTo0to1(55.0f));
        width->endChangeGesture();
        std::unique_ptr<juce::AudioProcessorEditor> suiteEditor(suite.createEditor());
        pump();
        auto* undoButton = dynamic_cast<juce::Button*>(findById(*suiteEditor, "undoButton"));
        require(undoButton != nullptr && undoButton->isEnabled(), "undo button enables after an edit");
        undoButton->triggerClick();
        pump();
        require(std::abs(suite.currentWidth()) < 0.25f, "undo button restores the parameter");
        width->beginChangeGesture();
        width->setValueNotifyingHost(width->convertTo0to1(55.0f));
        width->endChangeGesture();
        require(suiteEditor->keyPressed(juce::KeyPress('z', juce::ModifierKeys::commandModifier, 0)),
                "Ctrl or Cmd+Z is handled");
        require(std::abs(suite.currentWidth()) < 0.25f, "keyboard undo restores the parameter");
        require(suiteEditor->keyPressed(juce::KeyPress('z', juce::ModifierKeys::commandModifier
                                                            | juce::ModifierKeys::shiftModifier, 0)),
                "Shift+Ctrl or Cmd+Z is handled");
        require(std::abs(suite.currentWidth() - 55.0f) < 0.25f, "keyboard redo restores the parameter");

        suite.selectCompareSlot(1);
        require(suite.activeCompareSlot() == 1, "A/B toggle moves to B");
        require(std::abs(suite.currentWidth()) < 0.25f, "slot B still holds the earlier state");
        width->setValueNotifyingHost(width->convertTo0to1(15.0f));
        suite.selectCompareSlot(0);
        require(suite.activeCompareSlot() == 0, "A/B toggle returns to A");
        require(std::abs(suite.currentWidth() - 55.0f) < 0.25f, "slot A kept its width");
        suite.selectCompareSlot(1);
        require(std::abs(suite.currentWidth() - 15.0f) < 0.25f, "slot B kept its width");
        suite.copyCompareSlot(0, 1);
        require(std::abs(suite.currentWidth() - 55.0f) < 0.25f, "copy A to B updates the active B slot");
        suite.selectCompareSlot(0);
        require(std::abs(suite.currentWidth() - 55.0f) < 0.25f, "copy leaves A unchanged");
        suite.undo();
        require(suite.activeCompareSlot() == 0 && std::abs(suite.currentWidth()) < 0.25f,
                "undo in slot A reverts A's last edit and stays in A");
        suite.redo();
        suite.selectCompareSlot(1);
        require(!suite.canUndo(), "copying into a slot clears that slot's undo history");
        width->beginChangeGesture();
        width->setValueNotifyingHost(width->convertTo0to1(30.0f));
        width->endChangeGesture();
        width->beginChangeGesture();
        width->setValueNotifyingHost(width->convertTo0to1(45.0f));
        width->endChangeGesture();
        suite.selectCompareSlot(0);
        require(suite.canUndo() && !suite.canRedo() && std::abs(suite.currentWidth() - 55.0f) < 0.25f,
                "switching back to A brings back A's own history");
        suite.selectCompareSlot(1);
        suite.undo();
        require(suite.activeCompareSlot() == 1 && std::abs(suite.currentWidth() - 30.0f) < 0.25f,
                "undo in slot B reverts B's own last edit");

        suiteEditor->setSize(1020, 680);
        juce::MemoryBlock suiteState;
        suite.getStateInformation(suiteState);
        BassSpaceProcessor reopened;
        reopened.setStateInformation(suiteState.getData(), static_cast<int>(suiteState.getSize()));
        std::unique_ptr<juce::AudioProcessorEditor> reopenedEditor(reopened.createEditor());
        require(reopenedEditor->getWidth() == 1020 && reopenedEditor->getHeight() == 680,
                "editor size is saved with the session");
        require(reopened.activeCompareSlot() == suite.activeCompareSlot(), "compare slot is saved with the session");
        require(std::abs(reopened.currentWidth() - suite.currentWidth()) < 0.25f,
                "active parameters are saved with the compare slots");
        const int other = reopened.activeCompareSlot() == 0 ? 1 : 0;
        reopened.selectCompareSlot(other);
        require(std::abs(reopened.currentWidth() - 55.0f) < 0.25f, "the other compare slot is saved");

        auto presetDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                             .getChildFile("openBassSpace-preset-tests");
        presetDir.deleteRecursively();
        suite.setUserPresetDirectory(presetDir);
        auto& library = suite.presetLibrary();
        require(library.directory() == presetDir, "user presets use the requested directory");
        require(!library.saveUser("Flat", suite.currentParameterValues()), "factory names cannot be overwritten");
        require(!library.deleteUser("Wide upper only"), "factory presets cannot be deleted");
        require(library.isFactoryName("Solo bass"), "factory names stay recognised");
        require(library.saveUser("My mono", suite.currentParameterValues()), "user preset saves");
        require(library.filtered("my").size() == 1, "search finds the user preset");
        require(library.filtered("upper").size() == 1, "search finds a factory preset");
        require(library.setFavorite("Flat", true, true), "factory preset can be a favorite");
        require(library.setFavorite("My mono", false, true), "user preset can be a favorite");
        require(library.renameUser("My mono", "My wide"), "user preset renames");
        require(library.filtered("My mono").empty(), "renamed preset leaves its old name");
        library.rescan();
        bool factoryFavorite = false;
        bool userFavorite = false;
        for (const auto& entry : library.factory()) {
            if (entry.name == "Flat") {
                factoryFavorite = entry.favorite;
            }
        }
        for (const auto& entry : library.user()) {
            if (entry.name == "My wide") {
                userFavorite = entry.favorite;
            }
        }
        require(factoryFavorite && userFavorite, "favorites survive a rescan");
        alanmarcero::suite::PresetEntry custom;
        custom.name = "My wide";
        custom.factory = false;
        custom.values = suite.currentParameterValues();
        for (auto& value : custom.values) {
            if (value.first == "width") {
                value.second = 125.0f;
            }
        }
        suite.loadPreset(custom);
        require(std::abs(suite.currentWidth() - 125.0f) < 0.25f, "loading a user preset applies its values");
        require(suite.currentPresetName() == "My wide", "loading a user preset updates the name");
        require(library.deleteUser("My wide"), "user preset deletes");
        require(library.user().empty(), "deleted user preset is gone");
        require(library.factory().size() == 9, "factory bank remains after user preset edits");

        auto* bypass = suite.getBypassParameter();
        auto* output = suite.parameters.getParameter("output_db");
        auto* frequency = suite.parameters.getParameter("frequency");
        require(output != nullptr && frequency != nullptr, "bypass render parameters exist");
        frequency->setValueNotifyingHost(frequency->convertTo0to1(150.0f));
        width->setValueNotifyingHost(width->convertTo0to1(0.0f));
        output->setValueNotifyingHost(output->convertTo0to1(12.0f));
        auto* solo = suite.parameters.getParameter("solo_low");
        require(solo != nullptr, "solo parameter exists");
        solo->setValueNotifyingHost(0.0f);
        juce::AudioBuffer<float> bypassAudio(2, 512);
        juce::MidiBuffer bypassMidi;
        const auto fillBypass = [&bypassAudio](int block) {
            for (int sample = 0; sample < bypassAudio.getNumSamples(); ++sample) {
                const float value = 0.5f * std::sin(2.0f * 3.14159265f * 60.0f
                    * static_cast<float>(block * bypassAudio.getNumSamples() + sample) / 48000.0f);
                bypassAudio.setSample(0, sample, value);
                bypassAudio.setSample(1, sample, -value);
            }
        };
        for (int block = 0; block < 10; ++block) {
            fillBypass(block);
            suite.processBlock(bypassAudio, bypassMidi);
        }
        const float beforeBypass = bypassAudio.getSample(0, bypassAudio.getNumSamples() - 1);
        bypass->setValueNotifyingHost(1.0f);
        fillBypass(10);
        suite.processBlock(bypassAudio, bypassMidi);
        require(std::abs(bypassAudio.getSample(0, 0) - beforeBypass) < 0.05f,
                "engaging bypass does not jump");
        float maxStep = 0.0f;
        for (int sample = 1; sample < bypassAudio.getNumSamples(); ++sample) {
            maxStep = std::max(maxStep, std::abs(bypassAudio.getSample(0, sample) - bypassAudio.getSample(0, sample - 1)));
        }
        require(maxStep < 0.05f, "bypass crossfade has no click");
        for (int block = 11; block < 40; ++block) {
            fillBypass(block);
            suite.processBlock(bypassAudio, bypassMidi);
        }
        float settledError = 0.0f;
        for (int sample = 0; sample < bypassAudio.getNumSamples(); ++sample) {
            const float value = 0.5f * std::sin(2.0f * 3.14159265f * 60.0f
                * static_cast<float>(39 * bypassAudio.getNumSamples() + sample) / 48000.0f);
            settledError = std::max(settledError, std::abs(bypassAudio.getSample(0, sample) - value));
            settledError = std::max(settledError, std::abs(bypassAudio.getSample(1, sample) + value));
        }
        require(settledError < 0.02f, "settled bypass matches the dry input, including output trim");
        const float beforeReturn = bypassAudio.getSample(0, bypassAudio.getNumSamples() - 1);
        bypass->setValueNotifyingHost(0.0f);
        fillBypass(40);
        suite.processBlock(bypassAudio, bypassMidi);
        require(std::abs(bypassAudio.getSample(0, 0) - beforeReturn) < 0.05f,
                "leaving bypass does not jump");
    }

    {
        BassSpaceProcessor clicked;
        std::unique_ptr<juce::AudioProcessorEditor> clickedEditor(clicked.createEditor());
        auto* bypassButton = dynamic_cast<juce::Button*>(findById(*clickedEditor, "bypassButton"));
        require(bypassButton != nullptr && !clicked.currentBypass(), "bypass starts off");
        bypassButton->triggerClick();
        pump();
        require(clicked.currentBypass(), "clicking Bypass bypasses the plug-in");
        bypassButton->triggerClick();
        pump();
        require(!clicked.currentBypass(), "a second Bypass click turns bypass off");
    }

    {
        BassSpaceProcessor entry;
        std::unique_ptr<juce::AudioProcessorEditor> entryEditor(entry.createEditor());
        auto* crossover = findSlider(*entryEditor, "Crossover");
        auto* width = findSlider(*entryEditor, "Bass width");
        require(crossover != nullptr && width != nullptr, "dials for typed entry exist");

        const auto type = [](juce::Slider& slider, const juce::String& text) {
            auto* box = valueBoxOf(slider);
            require(box->isEditableOnSingleClick(), "a single click opens a value for typing");
            box->showEditor();
            require(box->getCurrentTextEditor() != nullptr, "clicking a value opens a text field");
            box->getCurrentTextEditor()->setText(text, false);
            box->hideEditor(false);
        };
        type(*crossover, "80");
        require(std::abs(entry.currentFrequency() - 80.0f) < 0.01f, "typing 80 sets the crossover to 80 Hz");
        type(*crossover, "0.2 kHz");
        require(std::abs(entry.currentFrequency() - 200.0f) < 0.01f, "typing 0.2 kHz sets the crossover to 200 Hz");
        entry.undo();
        require(std::abs(entry.currentFrequency() - 80.0f) < 0.01f, "undo reverts one typed value");

        const auto dragUp = [](juce::Slider& slider, float pixels, juce::ModifierKeys modifiers) {
            const auto source = juce::Desktop::getInstance().getMainMouseSource();
            const auto now = juce::Time::getCurrentTime();
            const juce::Point<float> start(20.0f, 20.0f);
            const auto event = [&](juce::Point<float> at) {
                return juce::MouseEvent(source, at, modifiers, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f,
                                        &slider, &slider, now, start, now, 1, true);
            };
            const double before = slider.valueToProportionOfLength(slider.getValue());
            slider.mouseDown(event(start));
            slider.mouseDrag(event(start.translated(0.0f, -pixels)));
            slider.mouseUp(event(start.translated(0.0f, -pixels)));
            return slider.valueToProportionOfLength(slider.getValue()) - before;
        };
        const juce::ModifierKeys leftButton(juce::ModifierKeys::leftButtonModifier);
        const double normalDrag = dragUp(*width, 40.0f, leftButton);
        const double fineDrag = dragUp(*width, 40.0f, leftButton.withFlags(juce::ModifierKeys::shiftModifier));
        require(normalDrag > 0.1 && std::abs(fineDrag / normalDrag - 0.1) < 0.02, "Shift-drag moves a tenth as far");

        require(width->getWantsKeyboardFocus() && findById(*entryEditor, "bypassButton")->getWantsKeyboardFocus(),
                "dials and buttons take keyboard focus");
        const float beforeKey = entry.currentWidth();
        require(width->keyPressed(juce::KeyPress(juce::KeyPress::upKey))
                    && std::abs(entry.currentWidth() - beforeKey - 2.0f) < 0.01f,
                "the up arrow steps a dial 1% of its range");
        entry.undo();
        require(std::abs(entry.currentWidth() - beforeKey) < 0.01f, "undo reverts one arrow-key step");
        width->keyPressed(juce::KeyPress(juce::KeyPress::upKey, juce::ModifierKeys::shiftModifier, 0));
        require(std::abs(entry.currentWidth() - beforeKey - 0.5f) < 0.01f, "Shift with an arrow steps one interval");
        width->keyPressed(juce::KeyPress(juce::KeyPress::pageUpKey));
        width->keyPressed(juce::KeyPress(juce::KeyPress::pageDownKey));
        width->keyPressed(juce::KeyPress(juce::KeyPress::pageUpKey));
        require(std::abs(entry.currentWidth() - beforeKey - 20.5f) < 0.01f, "Page Up and Page Down step 10% of the range");

        struct GestureCounter final : juce::AudioProcessorParameter::Listener {
            int gestures = 0;
            void parameterValueChanged(int, float) override {}
            void parameterGestureChanged(int, bool) override { ++gestures; }
        } gestureCounter;
        auto* widthParameter = entry.parameters.getParameter("width");
        widthParameter->addListener(&gestureCounter);
        const bool passedOn = !width->keyPressed(juce::KeyPress('a')) && !width->keyPressed(juce::KeyPress(juce::KeyPress::tabKey))
                              && !width->keyPressed(juce::KeyPress(juce::KeyPress::spaceKey));
        widthParameter->removeListener(&gestureCounter);
        require(passedOn && gestureCounter.gestures == 0, "keys a dial does not use pass on without a gesture");
    }

    {
        BassSpaceProcessor modes;
        std::unique_ptr<juce::AudioProcessorEditor> modesEditor(modes.createEditor());
        auto* slopeButton = dynamic_cast<juce::Button*>(findById(*modesEditor, "slopeButton"));
        auto* sideOnlyButton = dynamic_cast<juce::Button*>(findById(*modesEditor, "sideOnlyButton"));
        auto* slope = modes.parameters.getParameter("slope");
        auto* sideOnly = modes.parameters.getParameter("elliptical");
        require(slopeButton != nullptr && slopeButton->getButtonText() == "Slope 24 dB",
                "the slope button names the current 24 dB slope");
        slopeButton->triggerClick();
        pump();
        require(slopeButton->getButtonText() == "Slope 48 dB" && slope->getCurrentValueAsText() == "48 dB",
                "the slope button and the host name the same 48 dB slope");
        require(slope->getName(64) == "Slope" && sideOnly->getName(64) == "Side-only split"
                    && sideOnlyButton != nullptr && sideOnlyButton->getButtonText() == "Side-only split",
                "the host and the editor use one name for each mode");
    }

    {
        BassSpaceProcessor field;
        std::unique_ptr<juce::AudioProcessorEditor> fieldEditor(field.createEditor());
        auto* anchor = findById(*fieldEditor, "stereoField");
        require(anchor != nullptr, "stereo field is laid out");
        const auto wingsArea = anchor->getBounds().withTrimmedBottom(40);
        const auto monoBass = fieldEditor->createComponentSnapshot(wingsArea);
        field.setCurrentProgram(3);
        const auto flat = fieldEditor->createComponentSnapshot(wingsArea);
        require(changedPixels(monoBass, flat) > 30, "the stereo field draws the bass band, so Flat differs from mono bass");
    }

    {
        BassSpaceProcessor idle;
        idle.prepareToPlay(48000, 512);
        BassSpaceEditor idleEditor(idle);
        idleEditor.setVisible(true);
        auto* recorder = new RepaintRecorder();
        idleEditor.setCachedComponentImage(recorder);
        recorder->dirty.clear();
        idleEditor.refreshDisplay();
        require(recorder->dirty.isEmpty(), "a frame with the transport stopped repaints nothing");

        struct PlayingHost : juce::AudioPlayHead {
            juce::Optional<PositionInfo> getPosition() const override {
                PositionInfo position;
                position.setIsPlaying(true);
                position.setBpm(120.0);
                position.setPpqPosition(0.3);
                return position;
            }
        } playing;
        idle.setPlayHead(&playing);
        juce::AudioBuffer<float> silentBlock(2, 512);
        silentBlock.clear();
        juce::MidiBuffer noEvents;
        idle.processBlock(silentBlock, noEvents);
        idle.setPlayHead(nullptr);
        idleEditor.refreshDisplay();
        auto* ring = findById(idleEditor, "stereoField");
        require(!recorder->dirty.isEmpty() && ring->getBounds().contains(recorder->dirty.getBounds()),
                "a beat repaints only the stereo field");

        recorder->dirty.clear();
        auto* slopeParameter = idle.parameters.getParameter("slope");
        slopeParameter->setValueNotifyingHost(1.0f);
        pump();
        idleEditor.refreshDisplay();
        const auto& children = idleEditor.getChildren();
        const bool touchesDial = std::any_of(children.begin(), children.end(), [recorder](auto* child) {
            return dynamic_cast<juce::Slider*>(child) != nullptr && recorder->dirty.intersectsRectangle(child->getBounds());
        });
        require(!recorder->dirty.isEmpty() && !touchesDial, "a slope change repaints its button and the footer, not the dials");
    }

    {
        BassSpaceProcessor savedOnB;
        savedOnB.selectCompareSlot(1);
        juce::MemoryBlock slotState;
        savedOnB.getStateInformation(slotState);
        BassSpaceProcessor restoredOnB;
        restoredOnB.setStateInformation(slotState.getData(), static_cast<int>(slotState.getSize()));
        auto* restoredWidth = restoredOnB.parameters.getParameter("width");
        restoredWidth->beginChangeGesture();
        restoredWidth->setValueNotifyingHost(restoredWidth->convertTo0to1(70.0f));
        restoredWidth->endChangeGesture();
        restoredOnB.selectCompareSlot(0);
        require(!restoredOnB.canUndo(), "an edit in a restored slot B stays out of slot A's undo history");
    }

    {
        const auto stepDirectory = juce::File::getSpecialLocation(juce::File::tempDirectory)
                                       .getChildFile("openBassSpace-step-tests");
        stepDirectory.deleteRecursively();
        BassSpaceProcessor stepping;
        stepping.setUserPresetDirectory(stepDirectory);
        BassSpaceEditor steppingEditor(stepping);
        auto* previous = dynamic_cast<juce::Button*>(findById(steppingEditor, "previousPreset"));
        auto* next = dynamic_cast<juce::Button*>(findById(steppingEditor, "nextPreset"));
        auto* shownName = dynamic_cast<juce::Button*>(findById(steppingEditor, "presetButton"));
        require(previous != nullptr && next != nullptr && shownName != nullptr, "previous and next preset buttons exist");
        require(previous->getWidth() >= 40 && previous->getHeight() >= 40 && next->getWidth() >= 40 && next->getHeight() >= 40
                    && previous->getTooltip() == "Previous preset" && next->getTooltip() == "Next preset",
                "previous and next are 40 px buttons with tooltips");
        previous->triggerClick();
        pump();
        require(stepping.currentPresetName() == "Air tilt", "previous wraps from the first preset to the last");
        next->triggerClick();
        pump();
        require(stepping.currentPresetName() == "Mono under 120 Hz", "next wraps from the last preset to the first");
        next->triggerClick();
        pump();
        require(stepping.currentPresetName() == "Mono under 80 Hz", "next steps in the browser's order");

        stepping.parameters.getParameter("bypass")->setValueNotifyingHost(1.0f);
        stepping.parameters.getParameter("bypass")->setValueNotifyingHost(0.0f);
        steppingEditor.refreshDisplay();
        require(shownName->getButtonText() == "Mono under 80 Hz", "bypass does not mark the preset edited");
        auto* steppingWidth = stepping.parameters.getParameter("width");
        steppingWidth->setValueNotifyingHost(steppingWidth->convertTo0to1(40.0f));
        steppingEditor.refreshDisplay();
        require(shownName->getButtonText() == "Mono under 80 Hz *", "the first edit after a load appends *");
        stepping.selectCompareSlot(1);
        steppingEditor.refreshDisplay();
        require(shownName->getButtonText() == "Mono under 120 Hz", "slot B keeps its own preset name and marker");
        stepping.selectCompareSlot(0);
        steppingEditor.refreshDisplay();
        require(shownName->getButtonText() == "Mono under 80 Hz *", "slot A keeps its own preset name and marker");

        juce::MemoryBlock markedState;
        stepping.getStateInformation(markedState);
        BassSpaceProcessor markedReopened;
        markedReopened.setStateInformation(markedState.getData(), static_cast<int>(markedState.getSize()));
        require(markedReopened.currentPresetName() == "Mono under 80 Hz" && markedReopened.isPresetEdited(),
                "the session keeps the preset name and the edited marker");
        markedReopened.selectCompareSlot(1);
        require(markedReopened.currentPresetName() == "Mono under 120 Hz" && !markedReopened.isPresetEdited(),
                "the session keeps slot B's preset name and marker");

        next->triggerClick();
        pump();
        steppingEditor.refreshDisplay();
        require(shownName->getButtonText() == "Mono under 200 Hz", "loading a preset clears *");
        stepping.undo();
        steppingEditor.refreshDisplay();
        require(shownName->getButtonText() == "Mono under 80 Hz *", "undo brings back the name and the marker");

        BassSpaceProcessor otherInstance;
        otherInstance.setUserPresetDirectory(stepDirectory);
        require(otherInstance.presetLibrary().saveUser("Zed", otherInstance.currentParameterValues()),
                "another instance saves a user preset");
        stepping.setCurrentProgram(8);
        next->triggerClick();
        pump();
        require(stepping.currentPresetName() == "Zed", "next reaches a preset that another instance saved");

        otherInstance.presetLibrary().setFavorite("Flat", true, true);
        stepping.presetLibrary().setFavorite("Zed", false, true);
        otherInstance.presetLibrary().rescan();
        const auto& factory = otherInstance.presetLibrary().factory();
        require(std::any_of(factory.begin(), factory.end(), [](const auto& entry) { return entry.name == "Flat" && entry.favorite; }),
                "a favorite set in one instance survives a favorite set in another");
        stepDirectory.deleteRecursively();
    }

    {
        const auto browserDirectory = juce::File::getSpecialLocation(juce::File::tempDirectory)
                                          .getChildFile("openBassSpace-browser-tests");
        browserDirectory.deleteRecursively();
        BassSpaceProcessor browsing;
        browsing.setUserPresetDirectory(browserDirectory);
        auto& browsingLibrary = browsing.presetLibrary();
        browsingLibrary.saveUser("Alpha", browsing.currentParameterValues());
        browsingLibrary.saveUser("Beta", browsing.currentParameterValues());
        BassSpaceEditor browsingEditor(browsing);
        dynamic_cast<juce::Button*>(findById(browsingEditor, "presetButton"))->triggerClick();
        pump();
        auto* panel = findById(browsingEditor, "presetBrowser");
        auto* search = dynamic_cast<juce::TextEditor*>(findById(*panel, "presetSearch"));
        auto* nameField = dynamic_cast<juce::TextEditor*>(findById(*panel, "presetName"));
        auto* list = dynamic_cast<juce::ListBox*>(findById(*panel, "presetList"));
        const auto button = [panel](const juce::String& text) {
            const auto& children = panel->getChildren();
            const auto found = std::find_if(children.begin(), children.end(), [&text](auto* child) {
                auto* candidate = dynamic_cast<juce::Button*>(child);
                return candidate != nullptr && candidate->getButtonText() == text;
            });
            require(found != children.end(), "browser button exists");
            return dynamic_cast<juce::Button*>(*found);
        };
        auto* save = button("Save");
        auto* rename = button("Rename");
        auto* remove = button("Delete");
        require(search != nullptr && nameField != nullptr && list != nullptr, "the browser has a search field, a name field and a list");
        require(search->getJustificationType() == juce::Justification::centredLeft
                    && nameField->getJustificationType() == juce::Justification::centredLeft,
                "the browser's search and name fields are vertically centered");
        require(search->getTooltip().isNotEmpty() && nameField->getTooltip().isNotEmpty() && save->getTooltip().isNotEmpty()
                    && rename->getTooltip().isNotEmpty() && remove->getTooltip().isNotEmpty()
                    && button("Favorite")->getTooltip().isNotEmpty(),
                "the browser's fields and buttons have tooltips");

        const int alphaRow = static_cast<int>(browsingLibrary.factory().size());
        list->selectRow(alphaRow);
        search->setText("pha", true);
        pump();
        require(list->getSelectedRow() == 0 && list->getListBoxModel()->getNumRows() == 1,
                "filtering keeps the selection on the same preset");
        search->setText("Bet", true);
        pump();
        require(list->getSelectedRow() < 0 && !rename->isEnabled() && !remove->isEnabled(),
                "a preset the filter hides is deselected, so Rename cannot reach another preset");

        search->setText("", true);
        pump();
        list->selectRow(alphaRow);
        nameField->setText("Gamma", true);
        pump();
        rename->triggerClick();
        pump();
        require(browsingLibrary.hasUser("Gamma") && !browsingLibrary.hasUser("Alpha") && browsingLibrary.hasUser("Beta"),
                "Rename takes its name from the name field and renames the selected preset");
        nameField->setText("Gamma!", true);
        pump();
        save->triggerClick();
        pump();
        require(save->getButtonText() == "Replace?", "Save asks before writing over a preset that shares its file name");

        const auto storedWidth = [&browsingLibrary](const juce::String& name) {
            const auto& user = browsingLibrary.user();
            const auto entry = std::find_if(user.begin(), user.end(), [&name](const auto& candidate) { return candidate.name == name; });
            require(entry != user.end(), "the stored preset exists");
            const auto value = std::find_if(entry->values.begin(), entry->values.end(), [](const auto& pair) { return pair.first == "width"; });
            return value->second;
        };
        auto* browsingWidth = browsing.parameters.getParameter("width");
        browsingWidth->setValueNotifyingHost(browsingWidth->convertTo0to1(77.0f));
        nameField->setText("Beta", true);
        pump();
        save->triggerClick();
        pump();
        require(save->getButtonText() == "Replace?" && std::abs(storedWidth("Beta")) < 0.01f,
                "Save over an existing preset asks Replace? and writes nothing yet");
        save->triggerClick();
        pump();
        require(save->getButtonText() == "Save" && std::abs(storedWidth("Beta") - 77.0f) < 0.01f,
                "a second click replaces the preset");
        require(browsing.currentPresetName() == "Beta" && !browsing.isPresetEdited(), "saving names the preset and clears *");

        list->selectRow(alphaRow);
        remove->triggerClick();
        pump();
        require(remove->getButtonText() == "Delete?" && browsingLibrary.hasUser("Beta"),
                "Delete asks Delete? and removes nothing yet");
        list->selectRow(alphaRow + 1);
        require(remove->getButtonText() == "Delete", "selecting another preset cancels the question");
        list->selectRow(alphaRow);
        remove->triggerClick();
        pump();
        remove->triggerClick();
        pump();
        require(!browsingLibrary.hasUser("Beta") && browsingLibrary.hasUser("Gamma"), "a second click deletes the selected preset");
        browserDirectory.deleteRecursively();
    }

    {
        BassSpaceProcessor soloing;
        BassSpaceEditor soloEditor(soloing);
        require(!findById(soloEditor, "undoButton")->isEnabled(), "Undo with an empty history is disabled");
        auto* upper = findSlider(soloEditor, "Upper width");
        auto* crossover = findSlider(soloEditor, "Crossover");
        auto* mutedChip = findById(soloEditor, "upperMutedChip");
        soloing.parameters.getParameter("solo_low")->setValueNotifyingHost(1.0f);
        soloEditor.refreshDisplay();
        require(std::abs(upper->getAlpha() - 0.4f) < 0.01f && upper->isEnabled()
                    && mutedChip != nullptr && mutedChip->isVisible()
                    && upper->getTooltip().contains("Turn off Solo bass") && valueBoxOf(*upper)->getTooltip().contains("Turn off Solo bass")
                    && std::abs(crossover->getAlpha() - 1.0f) < 0.01f,
                "with Solo bass on, the upper-band dials draw dim, stay editable, show an inline chip, and say how to hear them");
        soloing.parameters.getParameter("solo_low")->setValueNotifyingHost(0.0f);
        soloEditor.refreshDisplay();
        require(std::abs(upper->getAlpha() - 1.0f) < 0.01f && !mutedChip->isVisible()
                    && !upper->getTooltip().contains("Solo bass")
                    && !valueBoxOf(*upper)->getTooltip().contains("Solo bass"),
                "turning Solo bass off brings the upper-band dials back");
    }

    {
        const auto collisionDirectory = juce::File::getSpecialLocation(juce::File::tempDirectory)
                                            .getChildFile("openBassSpace-collision-tests");
        collisionDirectory.deleteRecursively();
        BassSpaceProcessor colliding;
        colliding.setUserPresetDirectory(collisionDirectory);
        auto& collidingLibrary = colliding.presetLibrary();
        require(collidingLibrary.saveUser("Bass", colliding.currentParameterValues())
                    && collidingLibrary.saveUser("Lead", colliding.currentParameterValues()),
                "collision presets save");
        const auto named = [&collidingLibrary](const juce::String& name) {
            const auto& user = collidingLibrary.user();
            return std::any_of(user.begin(), user.end(), [&name](const auto& entry) { return entry.name == name; });
        };
        require(collidingLibrary.hasUser("Bass!"), "a name that saves to an existing preset's file counts as taken");
        require(!collidingLibrary.renameUser("Lead", "Bass!") && named("Bass") && named("Lead"),
                "Rename refuses a name that would write over another preset");
        require(collidingLibrary.renameUser("Bass", "Bass!") && named("Bass!") && collidingLibrary.user().size() == 2,
                "a rename that keeps the same file keeps the preset");
        collisionDirectory.deleteRecursively();
    }

    {
        BassSpaceProcessor locker;
        std::vector<juce::RangedAudioParameter*> rangedParams;
        for (auto* parameter : locker.getParameters()) {
            if (auto* ranged = dynamic_cast<juce::RangedAudioParameter*>(parameter)) {
                rangedParams.push_back(ranged);
            }
        }
        require(!rangedParams.empty(), "processor exposes ranged parameters");

        std::vector<float> lockedValues;
        lockedValues.reserve(rangedParams.size());
        alanmarcero::suite::PresetEntry oppositePreset;
        oppositePreset.name = "Opposite";
        oppositePreset.factory = false;

        for (auto* ranged : rangedParams) {
            const auto& id = ranged->paramID;
            require(!locker.isParamLocked(id), "parameters start unlocked");
            const float lockedNorm = ranged->getValue() < 0.5f ? 1.0f : 0.0f;
            const float oppositeNorm = 1.0f - lockedNorm;
            ranged->setValueNotifyingHost(lockedNorm);
            lockedValues.push_back(ranged->getValue());
            oppositePreset.values.emplace_back(id, ranged->convertFrom0to1(oppositeNorm));
            locker.setParamLocked(id, true);
            require(locker.isParamLocked(id), "every RangedAudioParameter ID can be locked");
        }
        require(locker.hasAnyLockedParams(), "hasAnyLockedParams reports active locks");

        {
            BassSpaceEditor lockEditor(locker);
            lockEditor.refreshDisplay();
            checkLayout(lockEditor, "with all parameters locked");
        }

        juce::MemoryBlock state;
        locker.getStateInformation(state);

        BassSpaceProcessor recalled;
        recalled.setStateInformation(state.getData(), static_cast<int>(state.getSize()));
        require(recalled.hasAnyLockedParams(), "locks survive getStateInformation/setStateInformation");

        std::vector<juce::RangedAudioParameter*> recalledParams;
        for (auto* parameter : recalled.getParameters()) {
            if (auto* ranged = dynamic_cast<juce::RangedAudioParameter*>(parameter)) {
                recalledParams.push_back(ranged);
            }
        }
        require(recalledParams.size() == rangedParams.size(), "restored parameter count matches");

        recalled.loadPreset(oppositePreset);
        for (size_t i = 0; i < recalledParams.size(); ++i) {
            auto* ranged = recalledParams[i];
            require(recalled.isParamLocked(ranged->paramID), "lock survives state recall and preset load");
            require(std::abs(ranged->getValue() - lockedValues[i]) < 1.0e-4f,
                    "locked parameter value is preserved across loadPreset");
        }

        recalled.setCurrentProgram(1);
        for (size_t i = 0; i < recalledParams.size(); ++i) {
            require(std::abs(recalledParams[i]->getValue() - lockedValues[i]) < 1.0e-4f,
                    "locked parameter value is preserved across setCurrentProgram");
        }

        recalled.unlockAllParams();
        require(!recalled.hasAnyLockedParams(), "unlockAllParams clears all locks");
        recalled.loadPreset(oppositePreset);
        for (size_t i = 0; i < recalledParams.size(); ++i) {
            require(!recalled.isParamLocked(recalledParams[i]->paramID), "unlocked parameter stays unlocked");
            require(std::abs(recalledParams[i]->getValue() - lockedValues[i]) > 0.25f,
                    "unlocked parameter updates on preset load");
        }
    }

    {
        BassSpaceProcessor footerCheck;
        footerCheck.parameters.getParameter("slope")->setValueNotifyingHost(1.0f);
        footerCheck.parameters.getParameter("elliptical")->setValueNotifyingHost(1.0f);
        BassSpaceEditor footerEditor(footerCheck);
        footerEditor.setSize(BassSpaceProcessor::minEditorWidth, BassSpaceProcessor::minEditorHeight);
        footerEditor.refreshDisplay();
        const int width = footerEditor.getWidth();
        const int height = footerEditor.getHeight();
        const auto hasBrightPixel = [&footerEditor](juce::Rectangle<int> bounds) {
            const auto image = footerEditor.createComponentSnapshot(bounds);
            const int pixelCount = image.getWidth() * image.getHeight();
            const auto indices = std::views::iota(0, pixelCount);
            return std::ranges::any_of(indices, [&image](int index) {
                const int x = index % image.getWidth();
                const int y = index / image.getWidth();
                return image.getPixelAt(x, y).getBrightness() > 0.45f;
            });
        };
        require(!hasBrightPixel({ width - 90, 8, 78, 32 }),
                "top-right header no longer draws the version label");
        require(hasBrightPixel({ width - 96, height - 26, 72, 18 }),
                "bottom-right footer draws the version label clear of the 24 px right margin");
        require(!hasBrightPixel({ width - 24, height - 26, 6, 18 }),
                "bottom-right version label stays at least 24 px from the right edge, clear of the 18x18 resize grip");
        require(!hasBrightPixel({ width - 140, height - 26, 36, 18 }),
                "bottom-right version label stays clear of the centered footer status text at minimum width");
    }

    std::cout << "openBassSpace v" << JucePlugin_VersionString
              << " checks passed and screenshot saved to " << outPath << "\n";
    return 0;
}
