// House Machine Synth: a two-oscillator synth built so House Machine can copy sounds onto it.
// Every control is a plain parameter, so Ableton Live (and House Machine) can see and set it.
#include <juce_audio_utils/juce_audio_utils.h>
#include <cmath>
#include <array>

namespace hm
{
static constexpr double twoPi = juce::MathConstants<double>::twoPi;
static const juce::StringArray waveNames { "Saw", "Rectangle", "Saturated", "Triangle", "Sine" };
static const juce::StringArray lfoShapes { "Sine", "Triangle", "Saw Up", "Saw Down", "Square", "Pulse" };
// LFO lengths in beats, slow to fast
static const std::array<double, 15> lfoBeats { 16, 8, 4, 3, 2, 1.5, 1, 0.75, 2.0 / 3, 0.5, 1.0 / 3, 0.25, 1.0 / 6, 0.125, 1.0 / 12 };
static const juce::StringArray lfoRateNames { "4 bars", "2 bars", "1 bar", "3 beats", "1/2", "1/4 dotted", "1/4", "1/8 dotted", "1/4 triplet", "1/8", "1/8 triplet", "1/16", "1/16 triplet", "1/32", "1/32 triplet" };

inline double polyBlep (double t, double dt)
{
    if (t < dt) { t /= dt; return t + t - t * t - 1.0; }
    if (t > 1.0 - dt) { t = (t - 1.0) / dt; return t * t + t + t + 1.0; }
    return 0.0;
}

inline double oscillator (int wave, double ph, double dt)
{
    switch (wave)
    {
        case 0: return 2.0 * ph - 1.0 - polyBlep (ph, dt);
        case 1: { double q = ph + 0.5; if (q >= 1.0) q -= 1.0; return ((ph < 0.5 ? 1.0 : -1.0) + polyBlep (ph, dt) - polyBlep (q, dt)) * 0.8; }
        case 2: return std::tanh (2.2 * std::sin (twoPi * ph) + 0.5 * (2.0 * ph - 1.0 - polyBlep (ph, dt)));
        case 3: return 1.0 - 4.0 * std::abs (ph - 0.5);
        default: return std::sin (twoPi * ph);
    }
}

inline double lfoValue (int shape, double ph) // 0..1
{
    switch (shape)
    {
        case 0: return 0.5 - 0.5 * std::cos (twoPi * ph);
        case 1: return ph < 0.5 ? ph * 2.0 : 2.0 - ph * 2.0;
        case 2: return ph;
        case 3: return 1.0 - ph;
        case 4: return ph < 0.5 ? 1.0 : 0.0;
        default: return ph < 0.25 ? 1.0 : 0.0;
    }
}

inline float dbToGain (float d) { return d <= -69.5f ? 0.0f : std::pow (10.0f, d / 20.0f); }

// The same envelope shape as House Machine's preview: linear attack, exponential decay and release.
struct Envelope
{
    double t = 0, level = 0, relLevel = 0, relT = 0; bool on = false, releasing = false;
    void start() { t = 0; on = true; releasing = false; }
    void release() { if (on && ! releasing) { releasing = true; relLevel = level; relT = 0; } }
    double next (double dt, float a, float d, float s, float r)
    {
        if (! on) return 0;
        if (! releasing)
        {
            const double A = std::max (0.001, a / 1000.0), D = std::max (0.005, d / 1000.0);
            level = t < A ? t / A : s + (1.0 - s) * std::exp (-(t - A) / (D * 0.45));
            t += dt;
        }
        else
        {
            level = relLevel * std::exp (-relT / (std::max (0.005, r / 1000.0) * 0.35));
            relT += dt;
            if (level < 0.0002) { on = false; level = 0; }
        }
        return level;
    }
};

struct Params
{
    std::atomic<float>* p[64] {};
    enum Id { w1, l1, o1, w2, l2, o2, det, noise, uni, uniDet, width,
              cut, res, envAmt, hp, keyTrack, a, d, s, r, fa, fd, fs, fr,
              drive, texture, lfoRate, lfoShape, lfoCut, lfoVol, lfoPan, lfoPhase, glide, vol, count };
    float operator[] (Id i) const { return p[i]->load(); }
};

class Voice : public juce::SynthesiserVoice
{
public:
    explicit Voice (const Params& prm) : P (prm) {}
    bool canPlaySound (juce::SynthesiserSound*) override { return true; }

    void startNote (int note, float vel, juce::SynthesiserSound*, int) override
    {
        target = note; velocity = vel;
        if (! amp.on || P[Params::glide] < 1.0f) current = note;
        for (auto& ph : phases) ph = rng.nextDouble();
        if (P[Params::w1] > 3.5f) phases[0] = 0.25; // sines start clean, without a click
        amp.start(); fenv.start(); s1 = s2 = s1r = s2r = hpL = hpR = 0;
    }
    void stopNote (float, bool allowTail) override
    {
        if (allowTail) { amp.release(); fenv.release(); }
        else { amp.on = false; clearCurrentNote(); }
    }
    void pitchWheelMoved (int) override {}
    void controllerMoved (int, int) override {}

    double lfo = 0; // set per block by the processor, 0..1

    void renderNextBlock (juce::AudioBuffer<float>& out, int start, int num) override
    {
        if (! amp.on) return;
        const double sr = getSampleRate(), dt = 1.0 / sr;
        const int wave1 = (int) P[Params::w1], wave2 = (int) P[Params::w2];
        const float g1 = dbToGain (P[Params::l1]), g2 = dbToGain (P[Params::l2]), gn = dbToGain (P[Params::noise]);
        const int voices = juce::jlimit (1, 7, (int) P[Params::uni]);
        const double k = 2.0 - 1.9 * P[Params::res], drive = P[Params::drive], tex = P[Params::texture], width = P[Params::width];
        const double glideMs = P[Params::glide];
        const float gain = dbToGain (P[Params::vol]) * (0.35f + 0.65f * velocity);
        const double lfoCut = P[Params::lfoCut] * (lfo - 0.5) * 2.0, lfoVol = 1.0 - P[Params::lfoVol] * (1.0 - lfo);
        const double pan = 0.5 + P[Params::lfoPan] * (lfo - 0.5), panL = std::min (1.0, 2.0 - 2.0 * pan), panR = std::min (1.0, 2.0 * pan);
        const double hpC = 1.0 - std::exp (-twoPi * P[Params::hp] / sr);
        for (int i = 0; i < num; ++i)
        {
            if (glideMs >= 1.0) current += (target - current) * (1.0 - std::exp (-dt / (glideMs / 1000.0)));
            const double f0 = 440.0 * std::pow (2.0, (current - 69.0) / 12.0);
            const double e = amp.next (dt, P[Params::a], P[Params::d], P[Params::s], P[Params::r]);
            const double fe = fenv.next (dt, P[Params::fa], P[Params::fd], P[Params::fs], P[Params::fr]);
            if (! amp.on) { clearCurrentNote(); break; }
            if ((i & 15) == 0)
            {
                double fc = P[Params::cut] * std::pow (2.0, P[Params::envAmt] * fe * (0.5 + 0.5 * velocity) + lfoCut
                                                           + P[Params::keyTrack] * (current - 60.0) / 12.0);
                fc = juce::jlimit (20.0, sr * 0.45, fc);
                const double g = std::tan (juce::MathConstants<double>::pi * fc / sr);
                c1 = 1.0 / (1.0 + g * (g + k)); c2 = g * c1; c3 = g * c2;
            }
            double L = 0, R = 0;
            for (int v = 0; v < voices; ++v)
            {
                const double spread = voices > 1 ? (v / (double) (voices - 1) - 0.5) : 0.0;
                const double detune = std::pow (2.0, spread * P[Params::uniDet] / 1200.0);
                const double fa = f0 * std::pow (2.0, (double) P[Params::o1]) * detune;
                const double fb = f0 * std::pow (2.0, (double) P[Params::o2] + P[Params::det] / 1200.0) / detune;
                double x = 0;
                if (g1 > 0) { x += oscillator (wave1, phases[v * 2], fa * dt) * g1; phases[v * 2] += fa * dt; if (phases[v * 2] >= 1) phases[v * 2] -= 1; }
                if (g2 > 0) { x += oscillator (wave2, phases[v * 2 + 1], fb * dt) * g2; phases[v * 2 + 1] += fb * dt; if (phases[v * 2 + 1] >= 1) phases[v * 2 + 1] -= 1; }
                const double side = spread * width * 2.0;
                L += x * (1.0 - std::max (0.0, side)); R += x * (1.0 + std::min (0.0, side));
            }
            const double nz = gn > 0 ? (rng.nextDouble() * 2.0 - 1.0) * gn : 0.0;
            L = L / std::sqrt ((double) voices) + nz; R = R / std::sqrt ((double) voices) + nz;
            if (tex > 0.01) { L = L * (1 - tex * 0.6) + std::sin (L * (2 + tex * 5)) * tex * 0.55; R = R * (1 - tex * 0.6) + std::sin (R * (2 + tex * 5)) * tex * 0.55; }
            const double yl = svf (L, s1, s2), yr = svf (R, s1r, s2r);
            hpL += hpC * (yl - hpL); hpR += hpC * (yr - hpR);
            const double sh = 1.3 + drive * 5.0, makeup = 1.0 - drive * 0.35;
            const double outL = std::tanh ((yl - hpL) * sh) * makeup * e * gain * lfoVol * panL;
            const double outR = std::tanh ((yr - hpR) * sh) * makeup * e * gain * lfoVol * panR;
            out.addSample (0, start + i, (float) outL);
            if (out.getNumChannels() > 1) out.addSample (1, start + i, (float) outR);
        }
    }

private:
    double svf (double x, double& a, double& b) const
    {
        const double v3 = x - b, v1 = c1 * a + c2 * v3, v2 = b + c2 * a + c3 * v3;
        a = 2 * v1 - a; b = 2 * v2 - b; return v2;
    }
    const Params& P;
    juce::Random rng;
    Envelope amp, fenv;
    std::array<double, 14> phases {};
    double current = 60, s1 = 0, s2 = 0, s1r = 0, s2r = 0, hpL = 0, hpR = 0, c1 = 0, c2 = 0, c3 = 0;
    int target = 60; float velocity = 1;
};

struct AnySound : juce::SynthesiserSound
{
    bool appliesToNote (int) override { return true; }
    bool appliesToChannel (int) override { return true; }
};

class Processor : public juce::AudioProcessor
{
public:
    Processor()
        : AudioProcessor (BusesProperties().withOutput ("Output", juce::AudioChannelSet::stereo(), true)),
          state (*this, nullptr, "HouseMachineSynth", layout())
    {
        const char* ids[] = { "w1", "l1", "o1", "w2", "l2", "o2", "det", "noise", "uni", "uniDet", "width",
                              "cut", "res", "envAmt", "hp", "keyTrack", "a", "d", "s", "r", "fa", "fd", "fs", "fr",
                              "drive", "texture", "lfoRate", "lfoShape", "lfoCut", "lfoVol", "lfoPan", "lfoPhase", "glide", "vol" };
        for (int i = 0; i < Params::count; ++i) prm.p[i] = state.getRawParameterValue (ids[i]);
        for (int i = 0; i < 16; ++i) synth.addVoice (new Voice (prm));
        synth.addSound (new AnySound());
    }

    static juce::AudioProcessorValueTreeState::ParameterLayout layout()
    {
        using namespace juce;
        std::vector<std::unique_ptr<RangedAudioParameter>> v;
        auto f = [&] (const char* id, const char* name, float lo, float hi, float def, float skew = 1.0f, const char* unit = "")
        {
            NormalisableRange<float> r (lo, hi); r.setSkewForCentre (skew == 1.0f ? (lo + hi) / 2 : skew);
            v.push_back (std::make_unique<AudioParameterFloat> (ParameterID { id, 1 }, name, r, def, AudioParameterFloatAttributes().withLabel (unit)));
        };
        auto c = [&] (const char* id, const char* name, const StringArray& items, int def)
        { v.push_back (std::make_unique<AudioParameterChoice> (ParameterID { id, 1 }, name, items, def)); };
        c ("w1", "Osc 1 Wave", waveNames, 0);
        f ("l1", "Osc 1 Level", -70, 0, -6, 1, "dB");
        f ("o1", "Osc 1 Octave", -2, 2, 0);
        c ("w2", "Osc 2 Wave", waveNames, 0);
        f ("l2", "Osc 2 Level", -70, 0, -70, 1, "dB");
        f ("o2", "Osc 2 Octave", -2, 2, 0);
        f ("det", "Osc 2 Detune", 0, 50, 0, 1, "ct");
        f ("noise", "Noise Level", -70, 0, -70, 1, "dB");
        f ("uni", "Unison Voices", 1, 7, 1);
        f ("uniDet", "Unison Detune", 0, 60, 12, 1, "ct");
        f ("width", "Stereo Width", 0, 1, 0);
        f ("cut", "Filter Cutoff", 20, 20000, 2000, 1000, "Hz");
        f ("res", "Filter Resonance", 0, 0.95f, 0.1f);
        f ("envAmt", "Filter Env Amount", 0, 8, 0, 1, "oct");
        f ("hp", "HP Cutoff", 10, 2000, 20, 200, "Hz");
        f ("keyTrack", "Filter Key Track", 0, 1, 0);
        f ("a", "Amp Attack", 1, 5000, 1, 300, "ms");
        f ("d", "Amp Decay", 5, 5000, 300, 500, "ms");
        f ("s", "Amp Sustain", 0, 1, 0.5f);
        f ("r", "Amp Release", 5, 5000, 120, 400, "ms");
        f ("fa", "Filter Attack", 1, 5000, 1, 300, "ms");
        f ("fd", "Filter Decay", 5, 5000, 250, 500, "ms");
        f ("fs", "Filter Sustain", 0, 1, 0);
        f ("fr", "Filter Release", 5, 5000, 120, 400, "ms");
        f ("drive", "Drive", 0, 1, 0);
        f ("texture", "Texture", 0, 1, 0);
        c ("lfoRate", "LFO Rate", lfoRateNames, 6);
        c ("lfoShape", "LFO Shape", lfoShapes, 0);
        f ("lfoCut", "LFO to Cutoff", 0, 6, 0, 1, "oct");
        f ("lfoVol", "LFO to Volume", 0, 1, 0);
        f ("lfoPan", "LFO to Pan", 0, 1, 0);
        f ("lfoPhase", "LFO Phase", 0, 1, 0);
        f ("glide", "Glide", 0, 1000, 0, 150, "ms");
        f ("vol", "Volume", -40, 6, -6, 1, "dB");
        return { v.begin(), v.end() };
    }

    void prepareToPlay (double sr, int) override { synth.setCurrentPlaybackSampleRate (sr); freePhase = 0; }
    void releaseResources() override {}
    bool isBusesLayoutSupported (const BusesLayout& l) const override { return l.getMainOutputChannelSet() == juce::AudioChannelSet::stereo(); }

    void processBlock (juce::AudioBuffer<float>& buf, juce::MidiBuffer& midi) override
    {
        juce::ScopedNoDenormals nd;
        buf.clear();
        // The LFO follows Live's beat, so a wobble copied from a song stays in time with it.
        double bpm = 120, ppq = -1;
        if (auto* ph = getPlayHead())
            if (auto pos = ph->getPosition())
            {
                if (pos->getBpm()) bpm = *pos->getBpm();
                if (pos->getIsPlaying() && pos->getPpqPosition()) ppq = *pos->getPpqPosition();
            }
        const double beats = lfoBeats[(size_t) juce::jlimit (0, (int) lfoBeats.size() - 1, (int) prm[Params::lfoRate])];
        double phase;
        if (ppq >= 0) phase = std::fmod (ppq / beats + prm[Params::lfoPhase], 1.0);
        else { freePhase = std::fmod (freePhase + buf.getNumSamples() / getSampleRate() * bpm / 60.0 / beats, 1.0); phase = std::fmod (freePhase + prm[Params::lfoPhase], 1.0); }
        const double value = lfoValue ((int) prm[Params::lfoShape], phase);
        for (int i = 0; i < synth.getNumVoices(); ++i) static_cast<Voice*> (synth.getVoice (i))->lfo = value;
        synth.renderNextBlock (buf, midi, 0, buf.getNumSamples());
    }

    juce::AudioProcessorEditor* createEditor() override { return new juce::GenericAudioProcessorEditor (*this); }
    bool hasEditor() const override { return true; }
    const juce::String getName() const override { return "House Machine Synth"; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 2.0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return "Default"; }
    void changeProgramName (int, const juce::String&) override {}
    void getStateInformation (juce::MemoryBlock& dest) override
    {
        if (auto xml = state.copyState().createXml()) copyXmlToBinary (*xml, dest);
    }
    void setStateInformation (const void* data, int size) override
    {
        if (auto xml = getXmlFromBinary (data, size))
            if (xml->hasTagName (state.state.getType())) state.replaceState (juce::ValueTree::fromXml (*xml));
    }

private:
    juce::AudioProcessorValueTreeState state;
    Params prm;
    juce::Synthesiser synth;
    double freePhase = 0;
};
} // namespace hm

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new hm::Processor(); }
