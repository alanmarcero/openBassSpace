#pragma once

#include "MidiCcControls.h"
#include "PresetLibrary.h"
#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>

namespace alanmarcero::suite {

struct SuiteActions {
    std::function<void()> undo;
    std::function<void()> redo;
    std::function<bool()> canUndo;
    std::function<bool()> canRedo;
    std::function<void()> selectA;
    std::function<void()> selectB;
    std::function<void()> copyAtoB;
    std::function<void()> copyBtoA;
    std::function<int()> activeSlot;
    std::function<juce::String()> presetName;
    std::function<void()> togglePresetBrowser;
    std::function<void()> previousPreset;
    std::function<void()> nextPreset;
    std::function<void(juce::Component&)> onBypassPopupMenu;
};

class PopupTextButton : public juce::TextButton {
public:
    using juce::TextButton::TextButton;
    std::function<void()> onPopupMenu;

    void mouseDown(const juce::MouseEvent& e) override {
        if (e.mods.isPopupMenu() || e.mods.isAltDown()) {
            if (onPopupMenu) {
                onPopupMenu();
            }
            return;
        }
        juce::TextButton::mouseDown(e);
    }

    void mouseDrag(const juce::MouseEvent& e) override {
        if (!(e.mods.isPopupMenu() || e.mods.isAltDown())) juce::TextButton::mouseDrag(e);
    }

    void mouseUp(const juce::MouseEvent& e) override {
        if (!(e.mods.isPopupMenu() || e.mods.isAltDown())) juce::TextButton::mouseUp(e);
    }

    void mouseDoubleClick(const juce::MouseEvent& e) override {
        if (!(e.mods.isPopupMenu() || e.mods.isAltDown())) juce::TextButton::mouseDoubleClick(e);
    }
};

class PresetBrowser : public juce::Component, private juce::ListBoxModel, private juce::Timer {
public:
    PresetBrowser(PresetLibrary& library,
                  std::function<ParameterSnapshot()> capture,
                  std::function<void(const PresetEntry&)> load);
    ~PresetBrowser() override;

    void refresh();
    void selectPreset(const juce::String& name);
    void paint(juce::Graphics& g) override;
    void resized() override;
    void visibilityChanged() override;
    bool keyPressed(const juce::KeyPress& key) override;

    std::function<void()> onChanged;
    std::function<void(const juce::String&)> onSaved;
    std::function<void(const juce::String&, const juce::String&)> onRenamed;

private:
    int getNumRows() override;
    void paintListBoxItem(int row, juce::Graphics& g, int width, int height, bool selected) override;
    void listBoxItemDoubleClicked(int row, const juce::MouseEvent&) override;
    void selectedRowsChanged(int lastRowSelected) override;
    void timerCallback() override;

    void arm(juce::TextButton& button, const juce::String& question);
    void disarm();
    void updateButtons();
    void loadSelected();
    [[nodiscard]] const PresetEntry* selected() const;

    PresetLibrary& library_;
    std::function<ParameterSnapshot()> capture_;
    std::function<void(const PresetEntry&)> load_;
    std::vector<PresetEntry> shown_;
    juce::TextEditor search_;
    juce::TextEditor name_;
    juce::ListBox list_{"presets", this};
    PopupTextButton save_{"Save"};
    PopupTextButton rename_{"Rename"};
    PopupTextButton remove_{"Delete"};
    PopupTextButton favorite_{"Favorite"};
    juce::TextButton* armed_ = nullptr;
    juce::String armedText_;
};

/// Text button with a right-aligned downward chevron indicator for dropdown triggers.
class DropdownButton final : public PopupTextButton {
public:
    using PopupTextButton::PopupTextButton;

    void paintButton(juce::Graphics& g, bool shouldDrawButtonAsHighlighted, bool shouldDrawButtonAsDown) override {
        auto& lf = getLookAndFeel();
        lf.drawButtonBackground(g, *this,
                                findColour(getToggleState() ? juce::TextButton::buttonOnColourId
                                                            : juce::TextButton::buttonColourId),
                                shouldDrawButtonAsHighlighted, shouldDrawButtonAsDown);
        const auto textColour = findColour(getToggleState() ? juce::TextButton::textColourOnId
                                                            : juce::TextButton::textColourOffId)
                                    .withMultipliedAlpha(isEnabled() ? 1.0f : 0.5f);
        g.setColour(textColour);
        g.setFont(lf.getTextButtonFont(*this, getHeight()));
        g.drawFittedText(getButtonText(), getLocalBounds().withTrimmedLeft(8).withTrimmedRight(24),
                         juce::Justification::centred, 1, 0.88f);

        const float cx = static_cast<float>(getWidth()) - 13.0f;
        const float cy = static_cast<float>(getHeight()) * 0.5f;
        juce::Path chevron;
        chevron.startNewSubPath(cx - 4.0f, cy - 2.0f);
        chevron.lineTo(cx, cy + 2.5f);
        chevron.lineTo(cx + 4.0f, cy - 2.0f);
        g.setColour(textColour.withMultipliedAlpha(0.85f));
        g.strokePath(chevron, juce::PathStrokeType(1.6f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    }
};

// Compact undo, A/B, bypass, and preset controls. Colours match the openBassSpace faceplate.
class SuiteStrip : public juce::Component {
public:
    SuiteStrip(juce::AudioProcessorValueTreeState& state, MidiCcMapping& mapping, const juce::String& bypassParameterId);

    void setActions(SuiteActions actions);
    void refresh();
    juce::Button& bypassControl() noexcept { return bypassButton_; }
    void paint(juce::Graphics& g) override;
    void resized() override;

    [[nodiscard]] juce::Rectangle<int> presetButtonBounds() const { return presetButton_.getBounds(); }

private:
    void styleButton(juce::TextButton& button, bool emphasised) const;

    SuiteActions actions_;
    PopupTextButton undoButton_{"Undo"};
    PopupTextButton redoButton_{"Redo"};
    PopupTextButton aButton_{"A"};
    PopupTextButton bButton_{"B"};
    PopupTextButton copyAtoB_{"Copy A to B"};
    PopupTextButton copyBtoA_{"Copy B to A"};
    PopupTextButton bypassButton_{"Bypass"};
    DropdownButton presetButton_{"Presets"};
    PopupTextButton previousPreset_{"<"};
    PopupTextButton nextPreset_{">"};
    std::unique_ptr<MidiCcButtonAttachment> bypassAttachment_;
};

} // namespace alanmarcero::suite
