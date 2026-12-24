#include "PluginProcessor.h"
#include "FactoryPresets.h"
#include "PluginEditor.h"
#include "MidiCcSpans.h"
#include <algorithm>
#include <cmath>

namespace {

juce::ValueTree slotTree(int index, const CompareSlot& slot) {
    auto tree = alanmarcero::suite::snapshotToTree("Slot", slot.values);
    tree.setProperty("index", index, nullptr);
    tree.setProperty("presetName", slot.presetName, nullptr);
    tree.setProperty("presetEdited", slot.presetEdited, nullptr);
    return tree;
}

alanmarcero::suite::ParameterSnapshot snapshotFromSlot(const juce::ValueTree& tree) {
    if (tree.getNumChildren() > 0 && tree.getChild(0).hasType("P")) {
        return alanmarcero::suite::snapshotFromTree(tree);
    }
    return {};
}

} // namespace

BassSpaceProcessor::BassSpaceProcessor()
    : AudioProcessor(BusesProperties()
                         .withInput("Input", juce::AudioChannelSet::stereo(), true)
                         .withOutput("Output", juce::AudioChannelSet::stereo(), true)),
      parameters(*this, nullptr, juce::Identifier("OpenBassSpaceParameters"),
                 bass_space::params::createParameterLayout()),
      presets_("openBassSpace", bass_space::factoryPresetEntries()),
      history_(*this,
               [this] { return captureMemory(); },
               [this](const juce::ValueTree& memory) { restoreMemory(memory); }) {
    freqParam_ = parameters.getRawParameterValue(bass_space::params::kFrequency);
    widthParam_ = parameters.getRawParameterValue(bass_space::params::kWidth);
    upperWidthParam_ = parameters.getRawParameterValue(bass_space::params::kUpperWidth);
    stereoizeParam_ = parameters.getRawParameterValue(bass_space::params::kStereoize);
    outputDbParam_ = parameters.getRawParameterValue(bass_space::params::kOutputDb);
    subDriveParam_ = parameters.getRawParameterValue(bass_space::params::kSubDrive);
    upperTiltParam_ = parameters.getRawParameterValue(bass_space::params::kUpperTilt);
    soloLowParam_ = parameters.getRawParameterValue(bass_space::params::kSoloLow);
    bypassParam_ = parameters.getRawParameterValue(bass_space::params::kBypass);
    slopeParam_ = parameters.getRawParameterValue(bass_space::params::kSlope);
    ellipticalParam_ = parameters.getRawParameterValue(bass_space::params::kElliptical);
    bypassIndex_ = getBypassParameter()->getParameterIndex();
    for (auto* parameter : getParameters()) {
        parameter->addListener(this);
    }

    currentProgram_ = 0;
    currentPresetName_ = bass_space::factoryPresets().front().name;
    dryBuffer_.setSize(2, 4096, false, false, true);
    slots_[0] = captureSlot();
    slots_[1] = slots_[0];
}

BassSpaceProcessor::~BassSpaceProcessor() {
    for (auto* parameter : getParameters()) {
        parameter->removeListener(this);
    }
}

// Host automation counts as an edit. Bypass and values the plug-in applies itself do not.
void BassSpaceProcessor::parameterValueChanged(int parameterIndex, float) {
    if (parameterIndex != bypassIndex_ && !applyingValues_.load(std::memory_order_relaxed)) {
        presetEdited_.store(true, std::memory_order_relaxed);
    }
}

void BassSpaceProcessor::prepareToPlay(double sampleRate, int samplesPerBlock) {
    processingRate_ = sampleRate;
    shaper_.prepare(sampleRate);
    outputCeilingGuard_.prepare(sampleRate);
    correlationMeter_.prepare(sampleRate);
    outputGain_.reset(sampleRate, 0.02);
    bypassMix_.reset(sampleRate, 0.010);
    dryBuffer_.setSize(2, juce::jmax(samplesPerBlock, 4096), false, false, true);
    reset();
}

void BassSpaceProcessor::releaseResources() {
    shaper_.reset();
    outputCeilingGuard_.reset();
}

void BassSpaceProcessor::reset() {
    artworkClock_.reset();
    shaper_.reset();
    outputCeilingGuard_.reset();
    const float decibels = outputDbParam_ != nullptr ? midiCc.valueFor(outputDbParam_) : 0.0f;
    outputGain_.setCurrentAndTargetValue(juce::Decibels::decibelsToGain(decibels));
    bypassMix_.setCurrentAndTargetValue(currentBypass() ? 0.0f : 1.0f);
    correlationMeter_.reset();
    correlation_.store(correlationMeter_.fullBand(), std::memory_order_relaxed);
    bassCorrelation_.store(correlationMeter_.lowBand(), std::memory_order_relaxed);
}

bool BassSpaceProcessor::isBusesLayoutSupported(const BusesLayout& layouts) const {
    const auto& mainInput = layouts.getMainInputChannelSet();
    const auto& mainOutput = layouts.getMainOutputChannelSet();

    if (mainInput != juce::AudioChannelSet::stereo() && mainInput != juce::AudioChannelSet::mono()) {
        return false;
    }

    return mainInput == mainOutput;
}

void BassSpaceProcessor::processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) {
    processAudio(buffer, midi, false);
}

void BassSpaceProcessor::processBlockBypassed(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) {
    processAudio(buffer, midi, true);
}

void BassSpaceProcessor::processAudio(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi, bool forceBypass) {
    juce::ScopedNoDenormals noDenormals;

    const int numChannels = buffer.getNumChannels();
    const int numSamples = buffer.getNumSamples();
    const int totalNumInputChannels = getTotalNumInputChannels();
    const int totalNumOutputChannels = getTotalNumOutputChannels();
    auto* playHead = getPlayHead();
    artworkClock_.update(playHead ? playHead->getPosition() : juce::Optional<juce::AudioPlayHead::PositionInfo>{},
                         numSamples, processingRate_);

    if (numChannels == 0 || numSamples == 0 || totalNumInputChannels == 0) {
        return;
    }

    for (int i = totalNumInputChannels; i < std::min(totalNumOutputChannels, numChannels); ++i) {
        buffer.clear(i, 0, numSamples);
    }

    renderMidiCcSpans(midi, numSamples, midiCc, [this, &buffer, forceBypass](int start, int count) {
        processRange(buffer, forceBypass, start, count);
    });
    correlation_.store(correlationMeter_.fullBand(), std::memory_order_relaxed);
    bassCorrelation_.store(correlationMeter_.lowBand(), std::memory_order_relaxed);
}

void BassSpaceProcessor::processRange(juce::AudioBuffer<float>& buffer, bool forceBypass, int start, int count) {
    const int numChannels = buffer.getNumChannels();
    const int maxSliceSamples = dryBuffer_.getNumSamples();
    if (dryBuffer_.getNumChannels() < std::min(2, numChannels) || maxSliceSamples <= 0) {
        return;
    }

    const float freq = currentFrequency();
    const float widthRatio = currentWidth() * 0.01f;

    const auto slopeMode = currentLr8Slope()
        ? analog_master::core::CrossoverSlope::LR8_48dB
        : analog_master::core::CrossoverSlope::LR4_24dB;

    shaper_.setCrossoverFrequency(freq);
    shaper_.setCrossoverSlope(slopeMode);
    shaper_.setEllipticalMode(currentElliptical());
    shaper_.setWidth(widthRatio);
    shaper_.setUpperWidth(currentUpperWidth() * 0.01f);
    shaper_.setStereoizeAmount(currentStereoize() * 0.01f);
    shaper_.setSubDrive(currentSubDrive() * 0.01f);
    shaper_.setUpperTiltDb(currentUpperTilt());
    shaper_.setSoloLow(currentSoloLow());

    const float decibels = outputDbParam_ != nullptr ? midiCc.valueFor(outputDbParam_) : 0.0f;
    outputGain_.setTargetValue(juce::Decibels::decibelsToGain(decibels));
    const bool bypassTarget = forceBypass || currentBypass();
    bypassMix_.setTargetValue(bypassTarget ? 0.0f : 1.0f);
    const bool mixBypass = bypassTarget || bypassMix_.isSmoothing();

    const int activeChannels = std::min(2, numChannels);
    const bool hasStereoInput = numChannels > 1 && getTotalNumInputChannels() > 1;
    correlationMeter_.setCrossover(freq, slopeMode);

    const int end = start + count;
    for (int offset = start; offset < end; offset += maxSliceSamples) {
        const int sliceSamples = std::min(maxSliceSamples, end - offset);
        for (int channel = 0; channel < activeChannels; ++channel) {
            dryBuffer_.copyFrom(channel, 0, buffer, channel, offset, sliceSamples);
        }

        float* left = buffer.getWritePointer(0, offset);
        float* right = hasStereoInput ? buffer.getWritePointer(1, offset) : nullptr;
        shaper_.processBlock(left, right, sliceSamples);

        float* channels[2] = { left, numChannels > 1 ? buffer.getWritePointer(1, offset) : nullptr };
        for (int sample = 0; sample < sliceSamples; ++sample) {
            const float gain = outputGain_.getNextValue();
            const float mix = mixBypass ? bypassMix_.getNextValue() : 1.0f;
            float wetLeft = channels[0][sample] * gain;
            float wetRight = channels[1] != nullptr ? channels[1][sample] * gain : wetLeft;
            outputCeilingGuard_.process(wetLeft, wetRight);

            const float dryLeft = dryBuffer_.getSample(0, sample);
            channels[0][sample] = dryLeft + mix * (wetLeft - dryLeft);
            if (channels[1] != nullptr) {
                const float dryRight = dryBuffer_.getSample(1, sample);
                channels[1][sample] = dryRight + mix * (wetRight - dryRight);
            }

            const float leftValue = channels[0][sample];
            correlationMeter_.process(leftValue, channels[1] != nullptr ? channels[1][sample] : leftValue);
        }
    }
}

juce::AudioProcessorEditor* BassSpaceProcessor::createEditor() {
    return new BassSpaceEditor(*this);
}

juce::AudioProcessorParameter* BassSpaceProcessor::getBypassParameter() const {
    return parameters.getParameter(bass_space::params::kBypass);
}

int BassSpaceProcessor::getNumPrograms() {
    return static_cast<int>(bass_space::factoryPresets().size());
}

int BassSpaceProcessor::getCurrentProgram() {
    return juce::jlimit(0, getNumPrograms() - 1, currentProgram_);
}

void BassSpaceProcessor::setCurrentProgram(int index) {
    const auto& bank = bass_space::factoryPresets();
    if (index < 0 || index >= static_cast<int>(bank.size())) {
        return;
    }

    alanmarcero::suite::PresetEntry entry;
    entry.name = bank[static_cast<size_t>(index)].name;
    entry.factory = true;
    entry.values = bass_space::valuesFor(bank[static_cast<size_t>(index)]);
    loadPreset(entry);
}

const juce::String BassSpaceProcessor::getProgramName(int index) {
    const auto& bank = bass_space::factoryPresets();
    if (index < 0 || index >= static_cast<int>(bank.size())) {
        return {};
    }
    return bank[static_cast<size_t>(index)].name;
}

void BassSpaceProcessor::setEditorSize(int width, int height) noexcept {
    editorWidth_ = juce::jlimit(minEditorWidth, 1800, width);
    editorHeight_ = juce::jlimit(minEditorHeight, 1400, height);
}

void BassSpaceProcessor::undo() {
    history_.activeHistory().undo();
}

void BassSpaceProcessor::redo() {
    history_.activeHistory().redo();
}

bool BassSpaceProcessor::canUndo() const {
    return history_.activeHistory().canUndo();
}

bool BassSpaceProcessor::canRedo() const {
    return history_.activeHistory().canRedo();
}

void BassSpaceProcessor::selectCompareSlot(int slot) {
    if ((slot != 0 && slot != 1) || slot == activeSlot_) {
        return;
    }

    slots_[static_cast<size_t>(activeSlot_)] = captureSlot();
    activeSlot_ = slot;
    history_.selectSlot(slot);
    const auto& next = slots_[static_cast<size_t>(slot)];
    applyValues(next.values);
    currentPresetName_ = next.presetName;
    presetEdited_.store(next.presetEdited, std::memory_order_relaxed);
}

void BassSpaceProcessor::copyCompareSlot(int from, int to) {
    if ((from != 0 && from != 1) || (to != 0 && to != 1) || from == to) {
        return;
    }

    if (from == activeSlot_) {
        slots_[static_cast<size_t>(from)] = captureSlot();
    }
    slots_[static_cast<size_t>(to)] = slots_[static_cast<size_t>(from)];
    history_.clearSlot(to);
    if (to == activeSlot_) {
        const auto& copied = slots_[static_cast<size_t>(to)];
        applyValues(copied.values);
        currentPresetName_ = copied.presetName;
        presetEdited_.store(copied.presetEdited, std::memory_order_relaxed);
    }
}

void BassSpaceProcessor::loadPreset(const alanmarcero::suite::PresetEntry& preset) {
    history_.performMutation("Preset", [this, preset] {
        applyValues(preset.values, true);
        currentPresetName_ = preset.name;
        presetEdited_.store(false, std::memory_order_relaxed);
        if (!preset.factory) {
            return;
        }
        const auto& bank = bass_space::factoryPresets();
        for (int i = 0; i < static_cast<int>(bank.size()); ++i) {
            if (preset.name.equalsIgnoreCase(bank[static_cast<size_t>(i)].name)) {
                currentProgram_ = i;
                return;
            }
        }
    });
}

void BassSpaceProcessor::markPresetSaved(const juce::String& name) {
    currentPresetName_ = name;
    presetEdited_.store(false, std::memory_order_relaxed);
}

void BassSpaceProcessor::markPresetRenamed(const juce::String& oldName, const juce::String& newName) {
    const auto trimmed = newName.trim();
    if (trimmed.isEmpty()) {
        return;
    }
    if (currentPresetName_.equalsIgnoreCase(oldName)) {
        currentPresetName_ = trimmed;
    }
    for (auto& slot : slots_) {
        if (slot.presetName.equalsIgnoreCase(oldName)) {
            slot.presetName = trimmed;
        }
    }
}

void BassSpaceProcessor::stepPreset(int delta) {
    presets_.rescan();
    const auto list = presets_.filtered({});
    const auto current = std::find_if(list.begin(), list.end(), [this](const alanmarcero::suite::PresetEntry& entry) {
        return entry.name.equalsIgnoreCase(currentPresetName_);
    });
    // A name missing from the list steps forward to the first preset or back to the last.
    const int fallback = delta > 0 ? -1 : 0;
    const int position = current == list.end() ? fallback : static_cast<int>(current - list.begin());
    const int count = static_cast<int>(list.size());
    loadPreset(list[static_cast<size_t>((position + delta + count) % count)]);
}

void BassSpaceProcessor::setUserPresetDirectory(const juce::File& directory) {
    presets_.setDirectory(directory);
}

bool BassSpaceProcessor::isParamLocked(const juce::String& paramId) const {
    std::lock_guard<std::mutex> lock(lockMutex_);
    return lockedParams_.count(paramId) > 0;
}

void BassSpaceProcessor::setParamLocked(const juce::String& paramId, bool locked) {
    if (locked && parameters.getParameter(paramId) == nullptr) {
        return;
    }
    std::lock_guard<std::mutex> lock(lockMutex_);
    if (locked) {
        lockedParams_.insert(paramId);
    } else {
        lockedParams_.erase(paramId);
    }
}

void BassSpaceProcessor::unlockAllParams() {
    std::lock_guard<std::mutex> lock(lockMutex_);
    lockedParams_.clear();
}

bool BassSpaceProcessor::hasAnyLockedParams() const {
    std::lock_guard<std::mutex> lock(lockMutex_);
    return !lockedParams_.empty();
}

alanmarcero::suite::ParameterSnapshot BassSpaceProcessor::currentParameterValues() const {
    alanmarcero::suite::ParameterSnapshot values;
    for (auto* parameter : getParameters()) {
        if (auto* ranged = dynamic_cast<juce::RangedAudioParameter*>(parameter)) {
            values.emplace_back(ranged->paramID, ranged->convertFrom0to1(ranged->getValue()));
        }
    }
    return values;
}

void BassSpaceProcessor::applyValues(const alanmarcero::suite::ParameterSnapshot& values, bool skipLocked) {
    applyingValues_.store(true, std::memory_order_relaxed);
    for (const auto& [id, value] : values) {
        if (skipLocked && isParamLocked(id)) {
            continue;
        }
        if (auto* parameter = parameters.getParameter(id)) {
            const float normalised = parameter->convertTo0to1(value);
            if (std::abs(parameter->getValue() - normalised) > 1.0e-5f) {
                parameter->setValueNotifyingHost(normalised);
            }
        }
    }
    applyingValues_.store(false, std::memory_order_relaxed);
}

CompareSlot BassSpaceProcessor::captureSlot() const {
    return { currentParameterValues(), currentPresetName_, isPresetEdited() };
}

juce::ValueTree BassSpaceProcessor::captureMemory() const {
    juce::ValueTree memory("SuiteMemory");
    memory.setProperty("program", currentProgram_, nullptr);
    memory.setProperty("presetName", currentPresetName_, nullptr);
    memory.setProperty("presetEdited", isPresetEdited(), nullptr);
    memory.appendChild(alanmarcero::suite::snapshotToTree("Params", currentParameterValues()), nullptr);
    return memory;
}

void BassSpaceProcessor::restoreMemory(const juce::ValueTree& memory) {
    currentProgram_ = juce::jlimit(0, getNumPrograms() - 1, static_cast<int>(memory.getProperty("program", currentProgram_)));
    currentPresetName_ = memory.getProperty("presetName", currentPresetName_).toString();
    if (auto params = memory.getChildWithName("Params"); params.isValid()) {
        applyValues(alanmarcero::suite::snapshotFromTree(params));
    }
    presetEdited_.store(memory.getProperty("presetEdited", false), std::memory_order_relaxed);
}

void BassSpaceProcessor::getStateInformation(juce::MemoryBlock& destination) {
    slots_[static_cast<size_t>(activeSlot_)] = captureSlot();

    juce::XmlElement root("OpenBassSpaceState");
    root.setAttribute("editorWidth", editorWidth_);
    root.setAttribute("editorHeight", editorHeight_);
    root.setAttribute("activeSlot", activeSlot_);
    root.setAttribute("currentProgram", currentProgram_);
    root.setAttribute("presetName", currentPresetName_);
    root.setAttribute("presetEdited", isPresetEdited());
    if (auto parameterXml = parameters.copyState().createXml()) {
        root.addChildElement(parameterXml.release());
    }
    for (int slot = 0; slot < 2; ++slot) {
        auto xml = slotTree(slot, slots_[static_cast<size_t>(slot)]).createXml();
        root.addChildElement(xml.release());
    }
    {
        std::lock_guard<std::mutex> lock(lockMutex_);
        if (!lockedParams_.empty()) {
            auto* lockedXml = root.createNewChildElement("LockedParams");
            for (const auto& id : lockedParams_) {
                auto* entry = lockedXml->createNewChildElement("Param");
                entry->setAttribute("id", id);
            }
        }
    }
    juce::ValueTree metadata("Metadata");
    midiCc.writeState(metadata);
    if (auto xml = metadata.getChild(0).createXml())
        root.addChildElement(xml.release());
    copyXmlToBinary(root, destination);
}

void BassSpaceProcessor::restoreParameterTree(juce::ValueTree tree) {
    if (!tree.isValid()) {
        return;
    }

    const auto ensureDefault = [&tree](const char* paramId, float defaultValue) {
        if (!tree.getChildWithProperty("id", paramId).isValid()) {
            juce::ValueTree child("PARAM");
            child.setProperty("id", paramId, nullptr);
            child.setProperty("value", defaultValue, nullptr);
            tree.appendChild(child, nullptr);
        }
    };
    ensureDefault(bass_space::params::kUpperWidth, 100.0f);
    ensureDefault(bass_space::params::kStereoize, 0.0f);
    ensureDefault(bass_space::params::kSubDrive, 0.0f); // Sub Level; ID kept for saved sessions
    ensureDefault(bass_space::params::kUpperTilt, 0.0f);
    ensureDefault(bass_space::params::kSoloLow, 0.0f);
    ensureDefault(bass_space::params::kBypass, 0.0f);
    ensureDefault(bass_space::params::kSlope, 0.0f);
    ensureDefault(bass_space::params::kElliptical, 0.0f);
    parameters.replaceState(tree);
    // replaceState skips a bool whose snapped value already matches, so a raw host value such as 0.6 stays.
    for (auto* parameter : getParameters())
        if (dynamic_cast<juce::AudioParameterBool*>(parameter) != nullptr && parameter->getValue() != std::round(parameter->getValue()))
            parameter->setValue(std::round(parameter->getValue()));
}

void BassSpaceProcessor::setStateInformation(const void* data, int sizeInBytes) {
    std::unique_ptr<juce::XmlElement> xmlState(getXmlFromBinary(data, sizeInBytes));
    if (xmlState == nullptr) {
        return;
    }

    if (xmlState->hasTagName(parameters.state.getType())) {
        unlockAllParams();
        midiCc.restoreState({});
        restoreParameterTree(juce::ValueTree::fromXml(*xmlState));
        activeSlot_ = 0;
        currentProgram_ = 0;
        currentPresetName_ = getProgramName(0);
        presetEdited_.store(false, std::memory_order_relaxed);
        slots_[0] = captureSlot();
        slots_[1] = slots_[0];
        history_.clear(activeSlot_);
        return;
    }

    if (!xmlState->hasTagName("OpenBassSpaceState")) {
        return;
    }

    if (auto* parameterXml = xmlState->getChildByName(parameters.state.getType().toString())) {
        restoreParameterTree(juce::ValueTree::fromXml(*parameterXml));
    }

    midiCc.restoreState(juce::ValueTree::fromXml(*xmlState));
    unlockAllParams();
    if (auto* lockedXml = xmlState->getChildByName("LockedParams")) {
        for (auto* child = lockedXml->getFirstChildElement(); child != nullptr; child = child->getNextElement()) {
            if (child->hasTagName("Param")) {
                setParamLocked(child->getStringAttribute("id"), true);
            }
        }
    }

    editorWidth_ = juce::jlimit(minEditorWidth, 1800, xmlState->getIntAttribute("editorWidth", editorWidth_));
    editorHeight_ = juce::jlimit(minEditorHeight, 1400, xmlState->getIntAttribute("editorHeight", editorHeight_));
    activeSlot_ = juce::jlimit(0, 1, xmlState->getIntAttribute("activeSlot", 0));
    currentProgram_ = juce::jlimit(0, getNumPrograms() - 1, xmlState->getIntAttribute("currentProgram", 0));
    currentPresetName_ = xmlState->getStringAttribute("presetName", getProgramName(currentProgram_));
    presetEdited_.store(xmlState->getBoolAttribute("presetEdited"), std::memory_order_relaxed);

    slots_[0] = captureSlot();
    slots_[1] = slots_[0];
    for (auto* child = xmlState->getFirstChildElement(); child != nullptr; child = child->getNextElement()) {
        if (!child->hasTagName("Slot")) {
            continue;
        }
        const int index = juce::jlimit(0, 1, child->getIntAttribute("index"));
        auto values = snapshotFromSlot(juce::ValueTree::fromXml(*child));
        if (!values.empty()) {
            slots_[static_cast<size_t>(index)] = { std::move(values), child->getStringAttribute("presetName", currentPresetName_),
                                                    child->getBoolAttribute("presetEdited") };
        }
    }

    history_.clear(activeSlot_);
    if (auto* editor = getActiveEditor()) {
        editor->setSize(editorWidth_, editorHeight_);
    }
}

// The VST3, AU, and standalone wrappers call this. It has to live in a file the plugin target compiles.
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() {
    return new BassSpaceProcessor();
}
