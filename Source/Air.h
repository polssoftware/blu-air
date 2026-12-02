#pragma once
#include <juce_dsp/juce_dsp.h>
#include <complex>

namespace blu
{
struct Filter
{
    double b0, b1, b2, a1, a2;

    enum class Type { bandPass, highPass, lowPass };

    static Filter make(Type type, double frequency, double rate, double q = 0.70710678)
    {
        const auto w = juce::MathConstants<double>::twoPi * frequency / rate;
        const auto c = std::cos(w);
        const auto alpha = std::sin(w) / (2.0 * q);
        const auto scale = 1.0 / (1.0 + alpha);
        const auto a1 = -2.0 * c * scale;
        const auto a2 = (1.0 - alpha) * scale;
        if (type == Type::bandPass)
            return { alpha * scale, 0.0, -alpha * scale, a1, a2 };
        const auto highPass = type == Type::highPass;
        const auto b0 = 0.5 * (1.0 + (highPass ? c : -c)) * scale;
        return { b0, (highPass ? -2.0 : 2.0) * b0, b0, a1, a2 };
    }

    std::complex<double> response(std::complex<double> z) const
    {
        return (b0 + b1 * z + b2 * z * z) / (1.0 + a1 * z + a2 * z * z);
    }

    struct Memory
    {
        float z1 = 0.0f, z2 = 0.0f;
        float tick(float input, const Filter& f)
        {
            const auto output = static_cast<float>(f.b0) * input + z1;
            z1 = static_cast<float>(f.b1) * input - static_cast<float>(f.a1) * output + z2;
            z2 = static_cast<float>(f.b2) * input - static_cast<float>(f.a2) * output;
            return output;
        }
    };
};

inline Filter midFilter(double rate) { return Filter::make(Filter::Type::bandPass, 4150.0, rate, 0.78); }
inline Filter highFilter(double rate) { return Filter::make(Filter::Type::highPass, 9200.0, rate, 0.67); }

struct Shape
{
    double base, bellHz, bellDb, bellQ, shelfHz, shelfDb, shelfQ;
};

constexpr Shape m10 { 0.525, 2345.242, -0.312, 0.976, 5113.636, 1.272, 0.603 };
constexpr Shape m25 { 0.609, 2189.135, -1.046, 0.980, 4493.552, 3.063, 0.619 };
constexpr Shape m100 { 0.836, 1767.067, -3.031, 0.992, 2817.028, 7.907, 0.662 };
constexpr Shape h10 { 0.653, 6695.560, -2.276, 1.067, 8787.195, 4.889, 0.668 };
constexpr Shape h25 { 1.158, 6634.642, -3.308, 0.844, 7376.575, 6.117, 0.697 };
constexpr Shape h100 { 1.911, 3074.319, -14.337, 1.049, 4302.983, 21.133, 0.562 };

inline Shape blendShape(const Shape& first, const Shape& second, double fraction)
{
    const auto mix = [fraction](double a, double b) { return a + fraction * (b - a); };
    return { mix(first.base, second.base), mix(first.bellHz, second.bellHz),
             mix(first.bellDb, second.bellDb), mix(first.bellQ, second.bellQ),
             mix(first.shelfHz, second.shelfHz), mix(first.shelfDb, second.shelfDb),
             mix(first.shelfQ, second.shelfQ) };
}

struct Curve
{
    Filter bell, shelf;
    float gain;

    static Curve make(double rate, const Shape& shape)
    {
        constexpr auto tau = juce::MathConstants<double>::twoPi;
        const auto bellW = tau * shape.bellHz / rate;
        const auto bellAlpha = std::sin(bellW) / (2.0 * shape.bellQ);
        const auto a = std::pow(10.0, shape.bellDb / 40.0);
        const auto center = -2.0 * std::cos(bellW);
        const auto bellScale = 1.0 / (1.0 + bellAlpha / a);
        const auto shelfW = tau * shape.shelfHz / rate;
        const auto b = std::pow(10.0, shape.shelfDb / 40.0);
        const auto c = std::cos(shelfW);
        const auto root = std::sqrt(b) * std::sin(shelfW) / shape.shelfQ;
        const auto plus = b + 1.0, minus = b - 1.0;
        const auto shelfScale = 1.0 / (plus - minus * c + root);
        return { { (1.0 + bellAlpha * a) * bellScale, center * bellScale,
                   (1.0 - bellAlpha * a) * bellScale, center * bellScale,
                   (1.0 - bellAlpha / a) * bellScale },
                 { b * (plus + minus * c + root) * shelfScale,
                   -2.0 * b * (minus + plus * c) * shelfScale,
                   b * (plus + minus * c - root) * shelfScale,
                   2.0 * (minus - plus * c) * shelfScale,
                   (plus - minus * c - root) * shelfScale },
                 static_cast<float>(std::pow(10.0, shape.base / 20.0)) };
    }

    std::complex<double> response(std::complex<double> z) const
    {
        return static_cast<double>(gain) * bell.response(z) * shelf.response(z);
    }
};

class CurveTable
{
public:
    void prepare(double rate, bool high)
    {
        const auto first = high ? h10 : m10;
        auto neutral = first;
        neutral.base = neutral.bellDb = neutral.shelfDb = 0.0;
        const auto quarter = high ? h25 : m25;
        const auto full = high ? h100 : m100;
        for (size_t i = 0; i < entries.size(); ++i)
        {
            const auto percent = static_cast<double>(i);
            const auto shape = i <= 10 ? blendShape(neutral, first, percent / 10.0)
                : i <= 25 ? blendShape(first, quarter, (percent - 10.0) / 15.0)
                          : blendShape(quarter, full, (percent - 25.0) / 75.0);
            entries[i] = Curve::make(rate, shape);
        }
    }

    Curve at(float percent) const
    {
        const auto amount = juce::jlimit(0.0f, 100.0f, percent);
        const auto index = static_cast<size_t>(amount);
        const auto& a = entries[index];
        if (amount == static_cast<float>(index))
            return a;
        const auto& b = entries[index + 1];
        const auto fraction = amount - static_cast<float>(index);
        const auto mix = [fraction](double x, double y) { return x + (y - x) * fraction; };
        const auto filter = [&mix](const Filter& x, const Filter& y)
        {
            return Filter { mix(x.b0, y.b0), mix(x.b1, y.b1), mix(x.b2, y.b2),
                            mix(x.a1, y.a1), mix(x.a2, y.a2) };
        };
        return { filter(a.bell, b.bell), filter(a.shelf, b.shelf),
                 static_cast<float>(mix(a.gain, b.gain)) };
    }

private:
    std::array<Curve, 101> entries {};
};

struct Envelope
{
    float value = 0.0f, attack = 0.0f, release = 0.0f;
    void prepare(double rate, double attackMs, double releaseMs)
    {
        value = 0.0f;
        attack = static_cast<float>(1.0 - std::exp(-1000.0 / (rate * attackMs)));
        release = static_cast<float>(1.0 - std::exp(-1000.0 / (rate * releaseMs)));
    }
    float tick(float level)
    {
        value += (level - value) * (level > value ? attack : release);
        return value;
    }
};

class Air
{
public:
    void prepare(double rate, float mid, float high, float out, bool bypass, bool dynamic)
    {
        midCurves.prepare(rate, false);
        highCurves.prepare(rate, true);
        midDetector = midFilter(rate);
        highDetector = highFilter(rate);
        sibilance = Filter::make(Filter::Type::bandPass, 7000.0, rate, 1.10);
        exciterInput = Filter::make(Filter::Type::highPass, 950.0, rate);
        exciterLimit = Filter::make(Filter::Type::lowPass, std::min(5700.0, rate / 9.0), rate);
        channels = {};
        broadband.prepare(rate, 3.0, 95.0);
        presence.prepare(rate, 1.3, 95.0);
        treble.prepare(rate, 0.9, 105.0);
        sib.prepare(rate, 0.7, 115.0);
        midProtection.prepare(rate, 3.0, 65.0);
        highProtection.prepare(rate, 2.0, 75.0);

        smoothMid.reset(rate, 0.025);
        smoothHigh.reset(rate, 0.025);
        smoothOut.reset(rate, 0.025);
        wet.reset(rate, 0.012);
        autoMix.reset(rate, 0.04);
        smoothMid.setCurrentAndTargetValue(mid);
        smoothHigh.setCurrentAndTargetValue(high);
        smoothOut.setCurrentAndTargetValue(juce::Decibels::decibelsToGain(out));
        wet.setCurrentAndTargetValue(bypass ? 0.0f : 1.0f);
        autoMix.setCurrentAndTargetValue(dynamic ? 1.0f : 0.0f);
        effectiveMid = effectiveHigh = 0.0f;
        airWasActive = analysisWasActive = false;
    }

    void setTargets(float mid, float high, float out, bool bypass, bool dynamic)
    {
        smoothMid.setTargetValue(mid);
        smoothHigh.setTargetValue(high);
        smoothOut.setTargetValue(juce::Decibels::decibelsToGain(out));
        wet.setTargetValue(bypass ? 0.0f : 1.0f);
        autoMix.setTargetValue(dynamic ? 1.0f : 0.0f);
    }

    void tick(float* const* audio, int count, int frame)
    {
        const auto mid = smoothMid.getNextValue();
        const auto high = smoothHigh.getNextValue();
        const auto output = smoothOut.getNextValue();
        const auto blend = wet.getNextValue();
        const auto adapt = autoMix.getNextValue();
        if (blend == 0.0f || (mid == 0.0f && high == 0.0f))
        {
            if (airWasActive)
            {
                channels = {};
                clearAnalysis();
                airWasActive = false;
            }
            effectiveMid = effectiveHigh = 0.0f;
            if (blend != 0.0f && output != 1.0f)
                for (int ch = 0; ch < count; ++ch)
                    audio[ch][frame] *= 1.0f + blend * (output - 1.0f);
            return;
        }

        airWasActive = true;
        if (adapt > 0.0f)
            updateAnalysis(audio, count, frame);
        else if (analysisWasActive)
            clearAnalysis();

        effectiveMid = mid / (1.0f + adapt * midProtection.value);
        effectiveHigh = high / (1.0f + adapt * highProtection.value);
        const auto midEq = midCurves.at(effectiveMid);
        const auto highEq = highCurves.at(effectiveHigh);
        for (int ch = 0; ch < count; ++ch)
        {
            auto& s = channels[static_cast<size_t>(ch)];
            auto& input = audio[ch][frame];
            const auto midOutput = s.mid.tick(input, midEq, effectiveMid > 0.0f);
            auto enhanced = s.high.tick(midOutput, highEq, effectiveHigh > 0.0f);
            if (adapt > 0.0f)
            {
                auto& x = s.exciter;
                auto band = x.input.tick(juce::jlimit(-8.0f, 8.0f, input), exciterInput);
                band = x.limit2.tick(x.limit1.tick(band, exciterLimit), exciterLimit);
                band = juce::jlimit(-0.85f, 0.85f, band);
                const auto harmonic = band * band * band;
                enhanced += adapt * (0.00242f * effectiveMid * x.mid.tick(harmonic, midDetector)
                                     + 0.00518f * effectiveHigh * x.high.tick(harmonic, highDetector));
            }
            input += blend * (enhanced * output - input);
        }
    }

    float effectiveMid = 0.0f, effectiveHigh = 0.0f;

private:
    struct Stage
    {
        Filter::Memory bell, shelf;
        bool enabled = false;
        float tick(float input, const Curve& curve, bool active)
        {
            if (!active)
            {
                if (enabled)
                    *this = {};
                return input;
            }
            enabled = true;
            return curve.gain * shelf.tick(bell.tick(input, curve.bell), curve.shelf);
        }
    };

    struct Channel
    {
        Stage mid, high;
        Filter::Memory midAnalysis, highAnalysis, sibAnalysis;
        struct Exciter { Filter::Memory input, limit1, limit2, mid, high; } exciter;
    };

    void clearAnalysis()
    {
        for (auto& channel : channels)
        {
            channel.midAnalysis = channel.highAnalysis = channel.sibAnalysis = {};
            channel.exciter = {};
        }
        broadband.value = presence.value = treble.value = sib.value = 0.0f;
        midProtection.value = highProtection.value = 0.0f;
        analysisWasActive = false;
    }

    void updateAnalysis(float* const* audio, int count, int frame)
    {
        analysisWasActive = true;
        float fullPeak = 0.0f, midPeak = 0.0f, highPeak = 0.0f, sibPeak = 0.0f;
        for (int ch = 0; ch < count; ++ch)
        {
            auto& s = channels[static_cast<size_t>(ch)];
            const auto input = juce::jlimit(-8.0f, 8.0f, audio[ch][frame]);
            fullPeak = std::max(fullPeak, std::abs(input));
            midPeak = std::max(midPeak, std::abs(s.midAnalysis.tick(input, midDetector)));
            highPeak = std::max(highPeak, std::abs(s.highAnalysis.tick(input, highDetector)));
            sibPeak = std::max(sibPeak, std::abs(s.sibAnalysis.tick(input, sibilance)));
        }

        const auto reference = 0.105f + broadband.tick(fullPeak);
        const auto midExcess = std::max(0.0f, presence.tick(midPeak) / reference - 0.17f);
        const auto highExcess = std::max(0.0f, treble.tick(highPeak) / reference - 0.095f);
        const auto sibExcess = std::max(0.0f, sib.tick(sibPeak) / reference - 0.12f);
        midProtection.tick(1.8f * midExcess + 0.9f * sibExcess);
        highProtection.tick(2.6f * highExcess + 1.85f * sibExcess);
    }

    std::array<Channel, 2> channels {};
    CurveTable midCurves, highCurves;
    Filter midDetector {}, highDetector {}, sibilance {}, exciterInput {}, exciterLimit {};
    Envelope broadband, presence, treble, sib, midProtection, highProtection;
    juce::SmoothedValue<float> smoothMid, smoothHigh, smoothOut, wet, autoMix;
    bool airWasActive = false, analysisWasActive = false;
};
}


