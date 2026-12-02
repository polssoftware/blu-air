#include <juce_audio_processors/juce_audio_processors.h>
#include "Air.h"

namespace blu
{
using State = juce::AudioProcessorValueTreeState;

class Processor final : public juce::AudioProcessor
{
public:
    Processor() : AudioProcessor(BusesProperties().withInput("Input", juce::AudioChannelSet::stereo(), true)
                                                   .withOutput("Output", juce::AudioChannelSet::stereo(), true)),
                  state(*this, nullptr, "BLUState", parameters()) {}

    static State::ParameterLayout parameters()
    {
        State::ParameterLayout layout;
        const auto percent = juce::AudioParameterFloatAttributes().withLabel("%").withStringFromValueFunction(
            [](float value, int) { return juce::String(value, 1) + "%"; });
        const auto decibels = juce::AudioParameterFloatAttributes().withLabel("dB").withStringFromValueFunction(
            [](float value, int) { return juce::String(value, 1) + " dB"; });
        layout.add(std::make_unique<juce::AudioParameterFloat>(juce::ParameterID("midAir", 1), "Mid Air",
                    juce::NormalisableRange<float>(0.0f, 100.0f, 0.1f), 0.0f, percent));
        layout.add(std::make_unique<juce::AudioParameterFloat>(juce::ParameterID("highAir", 1), "High Air",
                    juce::NormalisableRange<float>(0.0f, 100.0f, 0.1f), 0.0f, percent));
        layout.add(std::make_unique<juce::AudioParameterFloat>(juce::ParameterID("out", 1), "Out",
                    juce::NormalisableRange<float>(-24.0f, 12.0f, 0.1f), 0.0f, decibels));
        layout.add(std::make_unique<juce::AudioParameterBool>(juce::ParameterID("bypass", 1), "Bypass", false));
        layout.add(std::make_unique<juce::AudioParameterBool>(juce::ParameterID("dynamic", 1), "Dynamic", false));
        return layout;
    }

    const juce::String getName() const override { return "Blu Air"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return {}; }
    void changeProgramName(int, const juce::String&) override {}
    bool hasEditor() const override { return true; }
    juce::AudioProcessorEditor* createEditor() override;
    juce::AudioProcessorParameter* getBypassParameter() const override { return state.getParameter("bypass"); }

    bool isBusesLayoutSupported(const BusesLayout& layout) const override
    {
        const auto output = layout.getMainOutputChannelSet();
        return output == layout.getMainInputChannelSet()
            && (output == juce::AudioChannelSet::mono() || output == juce::AudioChannelSet::stereo());
    }

    void prepareToPlay(double newRate, int) override
    {
        air.prepare(newRate, mid->load(), high->load(), out->load(), bypass->load() != 0.0f, dynamic->load() != 0.0f);
        rate.store(static_cast<float>(newRate));
        activeSignal.store(false);
        hostBypass.store(false);
        recentPeak = 0.0f;
        peakDecay = static_cast<float>(std::exp(-1.0 / (newRate * 0.14)));
    }
    void releaseResources() override { activeSignal.store(false); }

    void getStateInformation(juce::MemoryBlock& data) override
    {
        if (auto xml = state.copyState().createXml())
            copyXmlToBinary(*xml, data);
    }
    void setStateInformation(const void* data, int bytes) override
    {
        if (auto xml = getXmlFromBinary(data, bytes); xml && xml->hasTagName(state.state.getType()))
        {
            auto restored = juce::ValueTree::fromXml(*xml);
            if (!restored.getChildWithProperty("id", "dynamic").isValid())
            {
                juce::ValueTree parameter("PARAM");
                parameter.setProperty("id", "dynamic", nullptr);
                parameter.setProperty("value", 0.0f, nullptr);
                restored.appendChild(parameter, nullptr);
            }
            state.replaceState(restored);
        }
    }

    void processBlock(juce::AudioBuffer<float>& samples, juce::MidiBuffer&) override { process(samples, false); }
    void processBlockBypassed(juce::AudioBuffer<float>& samples, juce::MidiBuffer&) override { process(samples, true); }
    using juce::AudioProcessor::processBlock;
    using juce::AudioProcessor::processBlockBypassed;

    State state;
    const std::atomic<float>* const mid = state.getRawParameterValue("midAir");
    const std::atomic<float>* const high = state.getRawParameterValue("highAir");
    const std::atomic<float>* const out = state.getRawParameterValue("out");
    const std::atomic<float>* const bypass = state.getRawParameterValue("bypass");
    const std::atomic<float>* const dynamic = state.getRawParameterValue("dynamic");
    std::atomic<float> rate { 44100.0f }, appliedMid { 0.0f }, appliedHigh { 0.0f };
    std::atomic<bool> activeSignal { false }, hostBypass { false }, analyzerOpen { false };

    static constexpr int fftOrder = 12;
    static constexpr int fftSize = 1 << fftOrder;
    struct Frame { float left, right; };

    bool readSpectrum(std::array<Frame, fftSize>& output)
    {
        const auto ready = fifo.getNumReady();
        if (ready < fftSize)
            return false;
        int first = 0, firstCount = 0, second = 0, secondCount = 0;
        fifo.prepareToRead(ready, first, firstCount, second, secondCount);
        const auto offset = ready - fftSize;
        for (int i = 0; i < fftSize; ++i)
        {
            const auto index = i + offset;
            const auto source = index < firstCount ? first + index : second + index - firstCount;
            output[static_cast<size_t>(i)] = frames[static_cast<size_t>(source)];
        }
        // Retain overlap so the FFT can refresh every 1024 new samples.
        fifo.finishedRead(ready - 3 * fftSize / 4);
        return true;
    }

private:
    void process(juce::AudioBuffer<float>& buffer, bool externallyBypassed)
    {
        juce::ScopedNoDenormals noDenormals;
        const auto channels = getMainBusNumInputChannels();
        const auto count = buffer.getNumSamples();
        for (int ch = channels; ch < buffer.getNumChannels(); ++ch)
            buffer.clear(ch, 0, count);
        if (count == 0 || channels == 0)
            return;
        hostBypass.store(externallyBypassed, std::memory_order_relaxed);
        air.setTargets(mid->load(), high->load(), out->load(), externallyBypassed || bypass->load() != 0.0f,
                       dynamic->load() != 0.0f);
        auto* const* data = buffer.getArrayOfWritePointers();
        float blockPeak = 0.0f;
        for (int i = 0; i < count; ++i)
        {
            blockPeak = std::max(blockPeak, std::abs(data[0][i]));
            if (channels == 2)
                blockPeak = std::max(blockPeak, std::abs(data[1][i]));
            air.tick(data, channels, i);
        }

        if (analyzerOpen.load(std::memory_order_relaxed))
        {
            recentPeak = std::max(blockPeak, recentPeak * std::pow(peakDecay, static_cast<float>(count)));
            activeSignal.store(recentPeak > 0.00002f, std::memory_order_relaxed);
            appliedMid.store(air.effectiveMid, std::memory_order_relaxed);
            appliedHigh.store(air.effectiveHigh, std::memory_order_relaxed);
            const auto write = fifo.write(count);
            const auto* right = data[channels - 1];
            for (int i = 0; i < write.blockSize1; ++i)
                frames[static_cast<size_t>(write.startIndex1 + i)] = { data[0][i], right[i] };
            for (int i = 0; i < write.blockSize2; ++i)
            {
                const auto source = write.blockSize1 + i;
                frames[static_cast<size_t>(write.startIndex2 + i)] = { data[0][source], right[source] };
            }
        }
    }

    Air air;
    float recentPeak = 0.0f, peakDecay = 0.0f;
    std::array<Frame, 32768> frames {};
    juce::AbstractFifo fifo { static_cast<int>(frames.size()) };
};

class Theme
{
public:
    static bool read()
    {
        return file().loadFileAsString().trim() == "dark";
    }

    static bool write(bool dark)
    {
        const auto settings = file();
        return settings.getParentDirectory().createDirectory().wasOk()
            && settings.replaceWithText(dark ? "dark\n" : "light\n");
    }

private:
    static juce::File file()
    {
#ifdef BLU_TEST_THEME
        static const juce::TemporaryFile testFile(".txt");
        return testFile.getFile();
#else
        return juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
            .getChildFile("polS Software").getChildFile("BLU").getChildFile("theme.txt");
#endif
    }
};

class Editor final : public juce::AudioProcessorEditor, private juce::Timer
{
public:
    explicit Editor(Processor& p) : AudioProcessorEditor(p), processor(p), dark(Theme::read()),
                                  midAttachment(p.state, "midAir", mid),
                                  highAttachment(p.state, "highAir", high),
                                  outAttachment(p.state, "out", out),
                                  bypassAttachment(p.state, "bypass", power),
                                  dynamicAttachment(p.state, "dynamic", dynamicButton)
    {
        addAndMakeVisible(canvas);
        for (auto* knob : { &mid, &high, &out })
        {
            knob->setLookAndFeel(&style);
            knob->setSliderStyle(juce::Slider::RotaryVerticalDrag);
            knob->setTextBoxStyle(juce::Slider::TextBoxBelow, false, 76, 21);
            knob->setVelocityModeParameters(0.35, 1, 0.0, true, juce::ModifierKeys::shiftModifier);
            knob->setDoubleClickReturnValue(true, 0.0);
            canvas.addAndMakeVisible(knob);
        }
        mid.setBounds(180, 243, 100, 151);
        high.setBounds(340, 243, 100, 151);
        out.setBounds(522, 300, 76, 94);
        mid.setName("Mid Air");
        high.setName("High Air");
        out.setName("Out");
        mid.setNumDecimalPlacesToDisplay(1);
        high.setNumDecimalPlacesToDisplay(1);
        out.setNumDecimalPlacesToDisplay(1);
        canvas.addChildComponent(power);
        canvas.addChildComponent(themeButton);
        canvas.addAndMakeVisible(dynamicButton);
        power.setBounds(566, 14, 32, 30);
        dynamicButton.setBounds(500, 14, 60, 30);
        themeButton.setBounds(462, 14, 32, 30);
        power.setTitle("Bypass");
        themeButton.setTitle("Light or dark theme");
        dynamicButton.setTitle("Dynamic Air");
        power.setVisible(true);
        themeButton.setVisible(true);
        themeButton.onClick = [this]
        {
            if (Theme::write(!dark))
                applyTheme(!dark);
        };

        spectrum.fill(-92.0f);
        applyTheme(dark);
        setResizable(true, false);
        setResizeLimits(496, 320, 1240, 800);
        getConstrainer()->setFixedAspectRatio(static_cast<double>(width) / height);
        setSize(width, height);
        processor.analyzerOpen.store(true);
        startTimerHz(30);
    }

    ~Editor() override
    {
        stopTimer();
        processor.analyzerOpen.store(false);
        for (auto* knob : { &mid, &high, &out })
            knob->setLookAndFeel(nullptr);
    }

    void resized() override
    {
        canvas.setBounds(0, 0, width, height);
        canvas.setTransform(juce::AffineTransform::scale(static_cast<float>(getWidth()) / width,
                                                         static_cast<float>(getHeight()) / height));
    }

private:
    static constexpr int width = 620, height = 400;
    static constexpr int graphPoints = 224;
    const juce::Rectangle<float> panel { 22, 58, 576, 171 };
    const juce::Rectangle<float> plot { 57, 70, 522, 138 };

    struct KnobStyle final : juce::LookAndFeel_V4
    {
        juce::Colour surface, outline;

        juce::Slider::SliderLayout getSliderLayout(juce::Slider& slider) override
        {
            auto layout = juce::LookAndFeel_V4::getSliderLayout(slider);
            layout.sliderBounds.setHeight(slider.getWidth() == 76 ? 50 : 100);
            layout.textBoxBounds.translate(0, -6);
            return layout;
        }
        void drawRotarySlider(juce::Graphics& g, int x, int y, int w, int h, float value,
                              float startAngle, float endAngle, juce::Slider&) override
        {
            const auto radius = static_cast<float>(std::min(w, h)) * 0.46f;
            const juce::Point<float> centre { x + w * 0.5f, y + h * 0.5f };
            const juce::Rectangle<float> face { centre.x - radius, centre.y - radius, 2 * radius, 2 * radius };
            g.setColour(surface);
            g.fillEllipse(face);
            g.setColour(outline);
            g.drawEllipse(face, 1.25f);
            const auto angle = startAngle + value * (endAngle - startAngle);
            g.setColour(juce::Colours::white);
            g.drawLine({ centre.getPointOnCircumference(radius * 0.46f, angle),
                         centre.getPointOnCircumference(radius * 0.80f, angle) }, 2.5f);
        }
    };

    struct Icon final : juce::Button
    {
        enum class Kind { power, theme, dynamic };
        Icon(juce::String name, Kind iconKind) : Button(std::move(name)), kind(iconKind)
        {
            setClickingTogglesState(kind != Kind::theme);
        }

        void paintButton(juce::Graphics& g, bool hover, bool down) override
        {
            const auto bounds = getLocalBounds().toFloat().reduced(0.8f);
            const auto centre = bounds.getCentre();
            const auto bypassed = kind == Kind::power && getToggleState();
            const auto active = kind == Kind::dynamic && getToggleState();
            g.setColour(bypassed ? juce::Colour(0xffc43a48) : active ? outline : face);
            g.fillRoundedRectangle(bounds, 6.0f);
            if (hover || down)
            {
                g.setColour(juce::Colours::white.withAlpha(down ? 0.19f : 0.11f));
                g.fillRoundedRectangle(bounds, 6.0f);
            }
            g.setColour(outline);
            g.drawRoundedRectangle(bounds, 6.0f, 1.0f);
            g.setColour(juce::Colours::white);
            juce::Path path;
            if (kind == Kind::dynamic)
            {
                if (active)
                    g.setColour(juce::Colour(0xff142b40));
                g.setFont(juce::Font(juce::FontOptions(10.5f, juce::Font::bold)));
                g.drawText("DYNAMIC", getLocalBounds(), juce::Justification::centred);
            }
            else if (kind == Kind::power)
            {
                path.addCentredArc(centre.x, centre.y + 1.0f, 6.0f, 6.0f, 0.0f, 0.65f, 5.63f, true);
                g.strokePath(path, juce::PathStrokeType(1.45f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
                g.drawLine(centre.x, centre.y - 7.0f, centre.x, centre.y, 1.55f);
            }
            else if (darkMode)
            {
                g.drawEllipse(centre.x - 3.6f, centre.y - 3.6f, 7.2f, 7.2f, 1.25f);
                for (int ray = 0; ray < 8; ++ray)
                {
                    const auto angle = ray * (juce::MathConstants<float>::twoPi / 8.0f);
                    g.drawLine({ centre.getPointOnCircumference(5.5f, angle),
                                 centre.getPointOnCircumference(7.4f, angle) }, 1.25f);
                }
            }
            else
            {
                path.addCentredArc(centre.x, centre.y, 6.6f, 6.6f, 0.0f, 1.56f, 6.08f, true);
                path.quadraticTo(centre.x - 4.7f, centre.y + 4.3f, centre.x + 6.6f, centre.y);
                path.closeSubPath();
                g.fillPath(path);
            }
        }

        Kind kind;
        bool darkMode = false;
        juce::Colour face, outline;
    };

    struct Canvas final : juce::Component
    {
        explicit Canvas(Editor& owner) : editor(owner) {}
        void paint(juce::Graphics& g) override { editor.paintCanvas(g); }
        Editor& editor;
    };

    void applyTheme(bool useDark)
    {
        dark = useDark;
        background = juce::Colour(dark ? 0xff142b40 : 0xff79c5f2);
        graph = juce::Colour(dark ? 0xff0c1d2d : 0xff277cac);
        ink = juce::Colour(dark ? 0xffe8f7ff : 0xff123b58);
        style.surface = juce::Colour(dark ? 0xff24455e : 0xff59a9d8);
        style.outline = juce::Colour(dark ? 0xff75c7ff : 0xffffffff);
        for (auto* knob : { &mid, &high, &out })
        {
            knob->setColour(juce::Slider::textBoxTextColourId, ink);
            knob->setColour(juce::Slider::textBoxBackgroundColourId, background);
            knob->setColour(juce::Slider::textBoxOutlineColourId, juce::Colours::transparentBlack);
            knob->setColour(juce::Slider::textBoxHighlightColourId, style.surface.withAlpha(0.45f));
            knob->repaint();
        }
        for (auto* button : { &themeButton, &dynamicButton, &power })
        {
            button->darkMode = dark;
            button->face = graph;
            button->outline = style.outline;
            button->repaint();
        }
        canvas.repaint();
    }

    void timerCallback() override
    {
        if (++themePoll >= 15)
        {
            themePoll = 0;
            if (const auto saved = Theme::read(); saved != dark)
                applyTheme(saved);
        }
        const auto bypassed = processor.bypass->load() != 0.0f || processor.hostBypass.load();
        const auto gainAlpha = bypassed ? 0.54f : 1.0f;
        for (auto* knob : { &mid, &high, &out })
            knob->setAlpha(gainAlpha);

        const auto freshAudio = processor.readSpectrum(fftFrames);
        idleFrames = freshAudio ? 0 : std::min(30, idleFrames + 1);
        if (freshAudio && !bypassed)
            updateSpectrum();
        else if (idleFrames > 3 || bypassed)
            for (auto& value : spectrum)
                value += 0.24f * (-92.0f - value);
        canvas.repaint();
    }

    void updateSpectrum()
    {
        for (size_t i = 0; i < fftFrames.size(); ++i)
        {
            fftLeft[i] = fftFrames[i].left;
            fftRight[i] = fftFrames[i].right;
        }
        window.multiplyWithWindowingTable(fftLeft.data(), fftFrames.size());
        window.multiplyWithWindowingTable(fftRight.data(), fftFrames.size());
        fft.performFrequencyOnlyForwardTransform(fftLeft.data(), true);
        fft.performFrequencyOnlyForwardTransform(fftRight.data(), true);
        const auto rate = processor.rate.load();
        constexpr auto fftSize = Processor::fftSize;
        for (int i = 0; i < graphPoints; ++i)
        {
            const auto bin = frequency(i) * fftSize / rate;
            const auto lower = juce::jlimit(0, fftSize / 2 - 1, static_cast<int>(bin));
            const auto upper = juce::jlimit(lower + 1, fftSize / 2,
                static_cast<int>(std::ceil(bin * 1.016)));
            float peak = 0.0f;
            for (int j = lower; j <= upper; ++j)
                peak = std::max(peak, std::max(fftLeft[static_cast<size_t>(j)], fftRight[static_cast<size_t>(j)]));
            const auto target = juce::Decibels::gainToDecibels(2.0f * peak / fftSize, -92.0f);
            auto& value = spectrum[static_cast<size_t>(i)];
            value += (target > value ? 0.39f : 0.145f) * (target - value);
        }
    }

    static float frequency(int index)
    {
        return 20.0f * std::pow(1000.0f, static_cast<float>(index) / (graphPoints - 1));
    }

    void paintCanvas(juce::Graphics& g)
    {
        g.fillAll(background);
        g.setColour(style.outline);
        g.drawRoundedRectangle(juce::Rectangle<float>(1, 1, width - 2, height - 2), 9.0f, 1.3f);
        g.setColour(ink);
        g.setFont(juce::Font(juce::FontOptions(30.0f, juce::Font::bold)));
        g.drawText("Blu Air", 22, 9, 180, 38, juce::Justification::centredLeft);
        drawGraph(g);

        g.setColour(ink.withAlpha(mid.getAlpha()));
        g.setFont(juce::Font(juce::FontOptions(15.0f, juce::Font::bold)));
        g.drawText("Mid Air", 174, 350, 112, 16, juce::Justification::centred);
        g.drawText("High Air", 334, 350, 112, 16, juce::Justification::centred);
        g.setFont(juce::Font(juce::FontOptions(12.0f, juce::Font::bold)));
        g.drawText("Out", 522, 350, 76, 16, juce::Justification::centred);
    }

    void drawGraph(juce::Graphics& g)
    {
        const auto bypassed = processor.bypass->load() != 0.0f || processor.hostBypass.load();
        const auto opacity = bypassed ? 0.55f : 1.0f;
        const auto white = juce::Colours::white;
        g.setColour(bypassed ? graph.interpolatedWith(juce::Colours::grey, 0.37f) : graph);
        g.fillRoundedRectangle(panel, 6.0f);
        g.setColour(style.outline.withMultipliedAlpha(opacity));
        g.drawRoundedRectangle(panel, 6.0f, 1.0f);
        const auto rate = processor.rate.load();
        if (graphRate != rate)
        {
            graphMid.prepare(rate, false);
            graphHigh.prepare(rate, true);
            graphRate = rate;
        }
        const auto midAmount = bypassed ? 0.0f : processor.mid->load();
        const auto highAmount = bypassed ? 0.0f : processor.high->load();
        const auto live = idleFrames < 5 && processor.activeSignal.load() && processor.dynamic->load() != 0.0f;
        const auto midEq = graphMid.at(live && midAmount > 0.0f ? processor.appliedMid.load() : midAmount);
        const auto highEq = graphHigh.at(live && highAmount > 0.0f ? processor.appliedHigh.load() : highAmount);
        constexpr int top = 18;
        const auto dbY = [this, top](float db)
        {
            return plot.getY() + (static_cast<float>(top) - db) * plot.getHeight() / static_cast<float>(top + 9);
        };
        const auto hzX = [this](float hz) { return plot.getX() + std::log10(hz / 20.0f) * plot.getWidth() / 3.0f; };
        g.setFont(juce::Font(juce::FontOptions(10.0f)));
        for (int db = -6; db <= top; db += 6)
        {
            const auto y = dbY(static_cast<float>(db));
            g.setColour(white.withAlpha((db == 0 ? 0.37f : 0.14f) * opacity));
            g.drawHorizontalLine(juce::roundToInt(y), plot.getX(), plot.getRight());
            g.setColour(white.withAlpha(0.88f * opacity));
            g.drawText(db == 0 ? "0 dB" : (db > 0 ? "+" : "") + juce::String(db),
                       24, juce::roundToInt(y) - 6, 29, 12,
                       juce::Justification::centredRight);
        }
        for (const auto hz : { 20, 50, 100, 200, 500, 1000, 2000, 5000, 10000, 20000 })
        {
            const auto x = juce::roundToInt(hzX(static_cast<float>(hz)));
            g.setColour(white.withAlpha(0.14f * opacity));
            g.drawVerticalLine(x, plot.getY(), plot.getBottom());
            g.setColour(white.withAlpha(0.88f * opacity));
            const auto label = hz >= 1000 ? juce::String(hz / 1000) + "k"
                                          : juce::String(hz) + (hz == 20 ? " Hz" : "");
            g.drawText(label, x - 18, 210, 36, 13, juce::Justification::centred);
        }

        juce::Path midPath, highPath, combined, fftPath;
        for (int i = 0; i < graphPoints; ++i)
        {
            const auto x = plot.getX() + plot.getWidth() * static_cast<float>(i) / (graphPoints - 1);
            const auto z = std::polar(1.0, -juce::MathConstants<double>::twoPi * frequency(i) / rate);
            const auto m = midEq.response(z);
            const auto h = highEq.response(z);
            const auto point = [i, x](juce::Path& path, float y)
            {
                if (i == 0) path.startNewSubPath(x, y);
                else path.lineTo(x, y);
            };
            const auto y = [&dbY](std::complex<double> response)
            {
                return dbY(static_cast<float>(juce::Decibels::gainToDecibels(std::abs(response), -24.0)));
            };
            point(midPath, y(m));
            point(highPath, y(h));
            point(combined, y(m * h));
            const auto db = spectrum[static_cast<size_t>(i)];
            point(fftPath, plot.getBottom() - plot.getHeight() * 0.87f * juce::jlimit(0.0f, 1.0f, (db + 92.0f) / 98.0f));
        }

        const juce::Graphics::ScopedSaveState scope(g);
        g.reduceClipRegion(plot.getSmallestIntegerContainer().expanded(1));
        if (!bypassed)
        {
            fftPath.lineTo(plot.getRight(), plot.getBottom());
            fftPath.lineTo(plot.getX(), plot.getBottom());
            fftPath.closeSubPath();
            g.setColour(juce::Colour(0xffb5e7ff).withAlpha(0.19f));
            g.fillPath(fftPath);
        }
        auto fill = combined;
        fill.lineTo(plot.getRight(), dbY(0.0f));
        fill.lineTo(plot.getX(), dbY(0.0f));
        fill.closeSubPath();
        g.setColour(white.withAlpha(0.12f * opacity));
        g.fillPath(fill);
        const std::array<float, 2> dashes { 3.0f, 4.0f };
        juce::Path dashed;
        const juce::PathStrokeType stroke(1.05f);
        stroke.createDashedStroke(dashed, midPath, dashes.data(), 2);
        g.setColour(white.withAlpha(0.50f * opacity));
        g.fillPath(dashed);
        stroke.createDashedStroke(dashed, highPath, dashes.data(), 2);
        g.setColour(juce::Colour(0xff94daff).withAlpha(0.86f * opacity));
        g.fillPath(dashed);
        g.setColour(white.withAlpha(opacity));
        g.strokePath(combined, juce::PathStrokeType(1.7f, juce::PathStrokeType::curved));
    }

    Processor& processor;
    bool dark;
    int themePoll = 0, idleFrames = 30;
    juce::Colour background, graph, ink;
    Canvas canvas { *this };
    KnobStyle style;
    juce::Slider mid, high, out;
    Icon power { "Bypass", Icon::Kind::power }, themeButton { "Theme", Icon::Kind::theme },
        dynamicButton { "Dynamic", Icon::Kind::dynamic };
    State::SliderAttachment midAttachment, highAttachment, outAttachment;
    State::ButtonAttachment bypassAttachment, dynamicAttachment;
    CurveTable graphMid, graphHigh;
    double graphRate = 0.0;
    juce::dsp::FFT fft { Processor::fftOrder };
    juce::dsp::WindowingFunction<float> window { Processor::fftSize, juce::dsp::WindowingFunction<float>::hann };
    std::array<Processor::Frame, Processor::fftSize> fftFrames {};
    std::array<float, Processor::fftSize * 2> fftLeft {}, fftRight {};
    std::array<float, graphPoints> spectrum {};
};

juce::AudioProcessorEditor* Processor::createEditor() { return new Editor(*this); }
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new blu::Processor(); }







