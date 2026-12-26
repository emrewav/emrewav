#include <juce_audio_utils/juce_audio_utils.h>
#include <juce_dsp/juce_dsp.h>

using APVTS = juce::AudioProcessorValueTreeState;

class Emrewav : public juce::AudioProcessor
{
public:
    Emrewav() : AudioProcessor (BusesProperties()
                    .withInput  ("Input",  juce::AudioChannelSet::stereo(), true)
                    .withOutput ("Output", juce::AudioChannelSet::stereo(), true)),
                params (*this, nullptr, "EMREWAV", layout()) {}

    static APVTS::ParameterLayout layout()
    {
        APVTS::ParameterLayout l;
        auto add = [&l] (const char* id, const char* name, float lo, float hi, float def)
        {
            l.add (std::make_unique<juce::AudioParameterFloat> (
                juce::ParameterID { id, 1 }, name, juce::NormalisableRange<float> (lo, hi, 0.01f), def));
        };
        add ("lowcut",   "Low Cut (Hz)",          20.0f,  300.0f,   80.0f);
        add ("bass",     "EQ Bass (dB)",         -12.0f,   12.0f,    0.0f);
        add ("mid",      "EQ Mid (dB)",          -12.0f,   12.0f,    0.0f);
        add ("air",      "EQ Air (dB)",          -12.0f,   12.0f,    0.0f);
        add ("dsfreq",   "De-Ess Freq (Hz)",    3000.0f, 10000.0f, 6000.0f);
        add ("dsthresh", "De-Ess Threshold (dB)", -60.0f,   0.0f,    0.0f);
        add ("thresh",   "Comp Threshold (dB)",   -60.0f,   0.0f,  -18.0f);
        add ("ratio",    "Comp Ratio",              1.0f,  20.0f,    3.0f);
        add ("attack",   "Comp Attack (ms)",        0.5f, 100.0f,   10.0f);
        add ("release",  "Comp Release (ms)",      10.0f, 500.0f,  100.0f);
        add ("makeup",   "Comp Makeup (dB)",        0.0f,  24.0f,    0.0f);
        add ("sat",      "Saturation",              0.0f,   1.0f,    0.0f);
        add ("dtime",    "Delay Time (ms)",        20.0f, 1000.0f, 300.0f);
        add ("dfb",      "Delay Feedback",          0.0f,   0.9f,    0.3f);
        add ("dmix",     "Delay Mix",               0.0f,   1.0f,    0.0f);
        add ("rsize",    "Reverb Size",             0.0f,   1.0f,    0.5f);
        add ("rdamp",    "Reverb Damping",          0.0f,   1.0f,    0.5f);
        add ("rmix",     "Reverb Mix",              0.0f,   1.0f,    0.15f);
        add ("output",   "Output (dB)",           -24.0f,  12.0f,    0.0f);
        return l;
    }

    void prepareToPlay (double sr, int block) override
    {
        rate = sr;
        juce::dsp::ProcessSpec spec { sr, (juce::uint32) block, (juce::uint32) getTotalNumOutputChannels() };
        lowCut.prepare (spec); bass.prepare (spec); mid.prepare (spec); air.prepare (spec);
        split.prepare (spec);
        comp.prepare (spec);
        makeup.prepare (spec); makeup.setRampDurationSeconds (0.02);
        out.prepare (spec);    out.setRampDurationSeconds (0.02);
        delay.setMaximumDelayInSamples ((int) (sr * 1.1));
        delay.prepare (spec);
        delaySamples.reset (sr, 0.1);
        delaySamples.setCurrentAndTargetValue (get ("dtime") * 0.001f * (float) sr);
        reverb.prepare (spec);
        envelope = 0.0f;
    }

    void releaseResources() override {}

    bool isBusesLayoutSupported (const BusesLayout& b) const override
    {
        const auto o = b.getMainOutputChannelSet();
        return o == b.getMainInputChannelSet()
            && (o == juce::AudioChannelSet::mono() || o == juce::AudioChannelSet::stereo());
    }

    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override
    {
        juce::ScopedNoDenormals noDenormals;
        using C = juce::dsp::IIR::ArrayCoefficients<float>;
        const int channels = buffer.getNumChannels();
        const int samples  = buffer.getNumSamples();
        juce::dsp::AudioBlock<float> block (buffer);
        juce::dsp::ProcessContextReplacing<float> ctx (block);

        auto gain = [this] (const char* id) { return juce::Decibels::decibelsToGain (get (id)); };

        // 1) Low cut + EQ
        *lowCut.state = C::makeHighPass   (rate, get ("lowcut"));
        *bass.state   = C::makeLowShelf   (rate, 200.0f,  0.707f, gain ("bass"));
        *mid.state    = C::makePeakFilter (rate, 2500.0f, 0.8f,   gain ("mid"));
        *air.state    = C::makeHighShelf  (rate, 10000.0f, 0.707f, gain ("air"));
        lowCut.process (ctx); bass.process (ctx); mid.process (ctx); air.process (ctx);

        // 2) De-esser: only the high band is turned down
        split.setCutoffFrequency (get ("dsfreq"));
        const float dsThresh = get ("dsthresh");
        const float att = std::exp (-1.0f / (float) (0.001 * rate));
        const float rel = std::exp (-1.0f / (float) (0.060 * rate));
        for (int i = 0; i < samples; ++i)
        {
            float low[2] {}, high[2] {}, peak = 0.0f;
            for (int ch = 0; ch < channels; ++ch)
            {
                split.processSample (ch, buffer.getSample (ch, i), low[ch], high[ch]);
                peak = juce::jmax (peak, std::abs (high[ch]));
            }
            const float c = peak > envelope ? att : rel;
            envelope = c * envelope + (1.0f - c) * peak;
            const float over = juce::Decibels::gainToDecibels (envelope) - dsThresh;
            const float g = over > 0.0f ? juce::Decibels::decibelsToGain (-over * 0.75f) : 1.0f;
            for (int ch = 0; ch < channels; ++ch)
                buffer.setSample (ch, i, low[ch] + high[ch] * g);
        }

        // 3) Compressor
        comp.setThreshold (get ("thresh"));
        comp.setRatio     (get ("ratio"));
        comp.setAttack    (get ("attack"));
        comp.setRelease   (get ("release"));
        comp.process (ctx);
        makeup.setGainDecibels (get ("makeup"));
        makeup.process (ctx);

        // 4) Saturation
        const float sat = get ("sat");
        if (sat > 0.0f)
        {
            const float k = 1.0f + sat * 5.0f;
            for (int ch = 0; ch < channels; ++ch)
            {
                auto* d = buffer.getWritePointer (ch);
                for (int i = 0; i < samples; ++i)
                    d[i] += sat * (std::tanh (k * d[i]) / k - d[i]);
            }
        }

        // 5) Delay
        delaySamples.setTargetValue (get ("dtime") * 0.001f * (float) rate);
        const float fb = get ("dfb"), dmix = get ("dmix");
        for (int i = 0; i < samples; ++i)
        {
            const float time = delaySamples.getNextValue();
            for (int ch = 0; ch < channels; ++ch)
            {
                const float in = buffer.getSample (ch, i);
                const float echo = delay.popSample (ch, time);
                delay.pushSample (ch, in + echo * fb);
                buffer.setSample (ch, i, in + echo * dmix);
            }
        }

        // 6) Reverb
        juce::dsp::Reverb::Parameters r;
        r.roomSize = get ("rsize");
        r.damping  = get ("rdamp");
        r.wetLevel = get ("rmix") * 0.33f;
        r.dryLevel = 0.5f;
        r.width    = 1.0f;
        reverb.setParameters (r);
        reverb.process (ctx);

        out.setGainDecibels (get ("output"));
        out.process (ctx);
    }

    juce::AudioProcessorEditor* createEditor() override { return new juce::GenericAudioProcessorEditor (*this); }
    bool hasEditor() const override { return true; }
    const juce::String getName() const override { return "Emrewav"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 10.0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}

    void getStateInformation (juce::MemoryBlock& data) override
    {
        if (auto xml = params.copyState().createXml())
            copyXmlToBinary (*xml, data);
    }

    void setStateInformation (const void* data, int size) override
    {
        if (auto xml = getXmlFromBinary (data, size))
            params.replaceState (juce::ValueTree::fromXml (*xml));
    }

private:
    float get (const char* id) const { return params.getRawParameterValue (id)->load(); }

    using Filter = juce::dsp::ProcessorDuplicator<juce::dsp::IIR::Filter<float>, juce::dsp::IIR::Coefficients<float>>;
    APVTS params;
    Filter lowCut, bass, mid, air;
    juce::dsp::LinkwitzRileyFilter<float> split;
    juce::dsp::Compressor<float> comp;
    juce::dsp::Gain<float> makeup, out;
    juce::dsp::DelayLine<float, juce::dsp::DelayLineInterpolationTypes::Linear> delay;
    juce::SmoothedValue<float> delaySamples;
    juce::dsp::Reverb reverb;
    double rate = 44100.0;
    float envelope = 0.0f;
};

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new Emrewav(); }
