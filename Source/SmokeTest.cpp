#define BLU_TEST_THEME 1
#include "Plugin.cpp"
#include <iostream>
#include <stdexcept>

static void require(bool condition, const char* message)
{
    if (!condition)
        throw std::runtime_error(message);
}

static void set(blu::Processor& p, const char* id, float value)
{
    auto& parameter = *p.state.getParameter(id);
    parameter.setValueNotifyingHost(parameter.convertTo0to1(value));
}

static double measure(double rate, int channels, float mid, float high, float out, bool bypass,
                      float amplitude, double hz, bool expectDry = false, bool dynamic = false)
{
    blu::Processor p;
    const auto layout = channels == 1 ? juce::AudioChannelSet::mono() : juce::AudioChannelSet::stereo();
    require(p.setBusesLayout({ { layout }, { layout } }), "Bus layout rejected");
    set(p, "midAir", mid);
    set(p, "highAir", high);
    set(p, "out", out);
    set(p, "bypass", bypass ? 1.0f : 0.0f);
    require(p.dynamic->load() == 0.0f, "Dynamic should be off by default");
    set(p, "dynamic", dynamic ? 1.0f : 0.0f);
    p.prepareToPlay(rate, 1024);
    require(p.getLatencySamples() == 0, "Unexpected latency");
    juce::MidiBuffer midi;
    double dry = 0.0, wet = 0.0;
    int frame = 0;
    for (int block = 0; frame < static_cast<int>(rate * 0.5); ++block)
    {
        constexpr std::array<int, 6> sizes { 1024, 47, 512, 1, 233, 819 };
        const auto size = sizes[static_cast<size_t>(block) % sizes.size()];
        juce::AudioBuffer<float> audio(channels, size);
        for (int ch = 0; ch < channels; ++ch)
            for (int i = 0; i < size; ++i)
                audio.setSample(ch, i, (ch == 0 ? 1.0f : -1.0f) * amplitude * static_cast<float>(
                    std::sin(juce::MathConstants<double>::twoPi * hz * (frame + i) / rate)));

        juce::AudioBuffer<float> original;
        original.makeCopyOf(audio);
        p.processBlock(audio, midi);
        for (int i = 0; i < size; ++i)
        {
            const auto output = audio.getSample(0, i);
            const auto input = original.getSample(0, i);
            require(std::isfinite(output) && std::abs(output) < 128.0f, "Unstable output");
            if (expectDry)
                require(output == input, "Dry path changed audio");
            if (channels == 2)
                require(output == -audio.getSample(1, i), "Channel symmetry changed");
            if (frame + i > rate * 0.3)
            {
                dry += input * input;
                wet += output * output;
            }
        }
        frame += size;
    }
    return 10.0 * std::log10(wet / dry);
}

static void testAutomationAndAnalyzer()
{
    blu::Processor p;
    constexpr auto rate = 48000.0;
    p.prepareToPlay(rate, 4096);
    p.analyzerOpen.store(true);
    juce::MidiBuffer midi;
    juce::AudioBuffer<float> audio(2, 4096);
    std::array<blu::Processor::Frame, blu::Processor::fftSize> captured {};
    set(p, "out", 12.0f);
    for (int pass = 0; pass < 2; ++pass)
    {
        for (int ch = 0; ch < 2; ++ch)
            std::fill_n(audio.getWritePointer(ch), audio.getNumSamples(), 0.1f);
        p.processBlock(audio, midi);
        for (int i = 1; i < audio.getNumSamples(); ++i)
            require(std::abs(audio.getSample(0, i) - audio.getSample(0, i - 1)) < 0.001f,
                    "Automation or bypass introduced a discontinuity");
        require(p.readSpectrum(captured), "Analyzer did not receive a complete frame");
        require(captured.back().left == audio.getSample(0, audio.getNumSamples() - 1),
                "Analyzer captured something other than final output");
        if (pass == 0)
            require(captured.back().left > 0.39f, "Output automation did not settle");
        else
            require(captured.back().left == 0.1f, "Bypass transition did not settle to dry audio");
        set(p, "bypass", 1.0f);
    }

    p.analyzerOpen.store(false);
    p.processBlock(audio, midi);
    require(!p.readSpectrum(captured), "Closed editor continued collecting analyzer data");
}

static juce::Colour sampleEditor(juce::AudioProcessorEditor& editor)
{
    return editor.createComponentSnapshot(editor.getLocalBounds()).getPixelAt(10, 48);
}

static void testStateAndTheme()
{
    require(!blu::Theme::read(), "Missing config should load Light Mode");
    blu::Processor p, q;
    std::unique_ptr<juce::AudioProcessorEditor> first(p.createEditor());
    std::unique_ptr<juce::AudioProcessorEditor> second(q.createEditor());
    const auto light = sampleEditor(*first);
    require(light == juce::Colour(0xff79c5f2), "Light editor background");
    auto* themeButton = dynamic_cast<juce::Button*>(first->getChildComponent(0)->getChildComponent(4));
    require(themeButton != nullptr && themeButton->getName() == "Theme", "Theme button missing");
    themeButton->onClick();
    require(blu::Theme::read(), "Theme button did not save Dark Mode");
    const auto dark = sampleEditor(*first);
    require(dark == juce::Colour(0xff142b40), "Dark editor background");
    for (int i = 0; i < 16; ++i)
    {
        juce::Thread::sleep(36);
        juce::Timer::callPendingTimersSynchronously();
    }
    require(sampleEditor(*second) == dark, "Open editors did not synchronize");
    first.reset();
    first.reset(p.createEditor());
    require(sampleEditor(*first) == dark, "Dark Mode did not persist on reopening");

    set(p, "midAir", 37.0f);
    set(p, "highAir", 64.0f);
    set(p, "out", -7.5f);
    set(p, "bypass", 1.0f);
    set(p, "dynamic", 1.0f);
    juce::MemoryBlock saved;
    p.getStateInformation(saved);
    q.setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
    require(std::abs(q.mid->load() - 37.0f) < 0.01f && std::abs(q.high->load() - 64.0f) < 0.01f
        && std::abs(q.out->load() + 7.5f) < 0.01f && q.bypass->load() == 1.0f
        && q.dynamic->load() == 1.0f, "Project state did not round-trip");
    auto legacy = p.state.copyState();
    legacy.removeChild(legacy.getChildWithProperty("id", "dynamic"), nullptr);
    juce::AudioProcessor::copyXmlToBinary(*legacy.createXml(), saved);
    q.setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
    require(q.dynamic->load() == 0.0f && q.bypass->load() == 1.0f, "Legacy project state did not restore");
    require(blu::Theme::read(), "Project state altered global preference");
    require(blu::Theme::write(false) && !blu::Theme::read(), "Light Mode was not persisted");
}

int main()
{
    try
    {
        juce::ScopedJuceInitialiser_GUI gui;
        const auto reference = [](float mid, float high, double frequency, double target)
        {
            const auto measured = measure(44100.0, 2, mid, high, 0, false, 0.03f, frequency);
            require(std::abs(measured - target) < 0.65, "Static EQ reference point");
        };
        reference(100, 0, 1530, -1.0);
        reference(100, 0, 4900, 7.35);
        reference(0, 100, 2940, -5.7);
        reference(0, 100, 5000, 8.0);
        reference(10, 0, 12000, 1.72);
        reference(0, 10, 5500, -0.54);
        reference(0, 10, 20000, 5.52);
        reference(25, 25, 2450, 0.76);
        reference(25, 25, 10000, 7.84);
        reference(25, 25, 20000, 10.95);
        for (const auto rate : { 44100.0, 48000.0, 88200.0, 96000.0, 176400.0, 192000.0 })
        {
            for (const auto channels : { 1, 2 })
            {
                measure(rate, channels, 0, 0, 0, false, 0.3f, 4000, true);
                measure(rate, channels, 100, 100, 12, true, 0.3f, 4000, true);
                require(std::abs(measure(rate, channels, 0, 0, 6, false, 0.1f, 2000) - 6.0) < 0.01, "Out gain");
                require(measure(rate, channels, 100, 0, 0, false, 0.03f, 5500) > 4.0, "Mid Air response");
                require(measure(rate, channels, 0, 100, 0, false, 0.03f, 16000) > 4.0, "High Air response");
                const auto quiet = measure(rate, channels, 100, 100, 0, false, 0.03f, 7000);
                const auto loud = measure(rate, channels, 100, 100, 0, false, 0.65f, 7000);
                require(std::abs(quiet - loud) < 0.01, "Static mode changed EQ with input level");
                require(loud > measure(rate, channels, 100, 100, 0, false, 0.65f, 7000, false, true) + 0.5,
                        "Sibilance adaptation");
                measure(rate, channels, 100, 100, 12, false, 1.0f, 12000);
            }
        }
        testAutomationAndAnalyzer();
        testStateAndTheme();
        std::cout << "BLU smoke tests passed: DSP, latency, state, and theme.\n";
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}


