#include <JuceHeader.h>
#include <BinaryData.h>
using namespace juce;
using APVTS = AudioProcessorValueTreeState;

static const char* knobIds[] = { "decay", "predelay", "low", "high", "shimmer", "mix" };
static const char* knobNames[] = { "DECAY", "PRE-DELAY", "LOW", "HIGH", "SHIMMER", "MIX" };
static const char* soundIds[] = { "decay", "predelay", "low", "high", "shimmer", "mix", "verb", "io", "mod", "on" };

static APVTS::ParameterLayout layout()
{
    APVTS::ParameterLayout l;
    const float def[] = { 4, 1, 5, 5, 0, 3 };
    for (int i = 0; i < 6; ++i) l.add (std::make_unique<AudioParameterFloat> (ParameterID { knobIds[i], 1 }, knobNames[i], 0.0f, 10.0f, def[i]));
    l.add (std::make_unique<AudioParameterChoice> (ParameterID { "verb", 1 }, "Verb", StringArray { "Plate", "Room", "Spring" }, 0));
    l.add (std::make_unique<AudioParameterChoice> (ParameterID { "io", 1 }, "I/O", StringArray { "Auto", "Mono", "Stereo" }, 0));
    l.add (std::make_unique<AudioParameterChoice> (ParameterID { "mod", 1 }, "Mod", StringArray { "Off", "Light", "Deep" }, 0));
    l.add (std::make_unique<AudioParameterBool> (ParameterID { "shimmer_angelic", 1 }, "Shimmer angelic", true));
    l.add (std::make_unique<AudioParameterBool> (ParameterID { "shimmer_floating", 1 }, "Shimmer floating", true));
    l.add (std::make_unique<AudioParameterBool> (ParameterID { "shimmer_atmospheric", 1 }, "Shimmer atmospheric", false));
    l.add (std::make_unique<AudioParameterBool> (ParameterID { "shimmer_dark", 1 }, "Shimmer dark", false));
    l.add (std::make_unique<AudioParameterBool> (ParameterID { "shimmer_cinematic", 1 }, "Shimmer cinematic", false));
    l.add (std::make_unique<AudioParameterBool> (ParameterID { "shimmer_crackling", 1 }, "Shimmer crackling", false));
    l.add (std::make_unique<AudioParameterBool> (ParameterID { "shimmer_grains", 1 }, "Shimmer grains", true));
    l.add (std::make_unique<AudioParameterBool> (ParameterID { "shimmer_textures", 1 }, "Shimmer textures", false));
    l.add (std::make_unique<AudioParameterBool> (ParameterID { "shimmer_drones", 1 }, "Shimmer drones", false));
    l.add (std::make_unique<AudioParameterBool> (ParameterID { "on", 1 }, "On", true));
    return l;
}

struct DelayLine
{
    std::vector<float> b; int w = 0;
    void size (double n) { b.assign ((size_t) n + 4, 0.0f); w = 0; }
    float read (float d) const
    {
        float p = (float) w - d; while (p < 0) p += (float) b.size();
        const int i = (int) p; const float f = p - (float) i;
        return b[(size_t) i % b.size()] * (1 - f) + b[(size_t) (i + 1) % b.size()] * f;
    }
    void write (float x) { b[(size_t) w] = x; w = (w + 1) % (int) b.size(); }
};



struct Amp : AudioProcessor
{
    APVTS apvts { *this, nullptr, "THREMOON", layout() };
    DelayLine pre[2], vib[2], fdn[8], diff[2][3], pitch[2], shimmerLoop[2];
    float damp[8] {}, apx[2][40] {}, apy[2][40] {}, lfo = 0, phase = 0;
    dsp::IIR::Filter<float> lo[2], hi[2];
    SmoothedValue<float> dry, wet, preT, feedbackGain[8];
    float limiterGain = 1.0f;
    float wetTailGain = 1.0f;
    float inputEnvelope = 0.0f;
    int inputSilenceSamples = 0;
    double sr = 44100;

    Amp() : AudioProcessor (BusesProperties().withInput ("In", AudioChannelSet::stereo()).withOutput ("Out", AudioChannelSet::stereo())) {}
    float v (const String& id) const { return apvts.getRawParameterValue (id)->load(); }
    void set (const String& id, float x) { auto* p = apvts.getParameter (id); p->setValueNotifyingHost (p->convertTo0to1 (x)); }
    String snapshot() const
    {
        XmlElement x ("PRESET");
        for (auto* id : soundIds) x.setAttribute (id, (double) v (id));
        return x.toString();
    }
    bool restore (const String& text)
    {
        auto x = parseXML (text);
        if (x == nullptr || ! x->hasTagName ("PRESET")) return false;
        for (auto* id : soundIds) if (x->hasAttribute (id)) set (id, (float) x->getDoubleAttribute (id));
        return true;
    }
    bool favOn() const { return apvts.state.getProperty ("favOn", false); }
    void favTap()
    {
        auto& s = apvts.state;
        if (favOn())
        {
            // Toggle favourite off and return to the sound that was active before it.
            if (s.hasProperty ("prev")) restore (s["prev"].toString());
            s.setProperty ("favOn", false, nullptr);
        }
        else
        {
            // If no favourite has been stored yet, use the current settings as it.
            s.setProperty ("prev", snapshot(), nullptr);
            if (! s.hasProperty ("fav")) s.setProperty ("fav", snapshot(), nullptr);
            restore (s["fav"].toString());
            s.setProperty ("favOn", true, nullptr);
        }
    }
    void favHold()
    {
        if (! favOn()) apvts.state.setProperty ("prev", snapshot(), nullptr);
        apvts.state.setProperty ("fav", snapshot(), nullptr);
        apvts.state.setProperty ("favOn", true, nullptr);
    }

    bool isBusesLayoutSupported (const BusesLayout& b) const override
    {
        auto s = b.getMainInputChannelSet();
        return s == b.getMainOutputChannelSet() && (s == AudioChannelSet::mono() || s == AudioChannelSet::stereo());
    }
    void prepareToPlay (double rate, int) override
    {
        sr = rate;
        for (int c = 0; c < 2; ++c)
        {
            pre[c].size (sr * 0.3); vib[c].size (sr * 0.02); pitch[c].size (sr * 0.1); shimmerLoop[c].size (sr * 0.6);
            for (int i = 0; i < 3; ++i) diff[c][i].size (sr * 0.02);
            lo[c].reset(); hi[c].reset();
        }
        for (auto& f : fdn) f.size (sr * 0.12);
        zeromem (damp, sizeof (damp)); zeromem (apx, sizeof (apx)); zeromem (apy, sizeof (apy));
        dry.reset (sr, 0.03); wet.reset (sr, 0.03); preT.reset (sr, 0.1);
        for (auto& gain : feedbackGain) gain.reset (sr, 0.05);
        limiterGain = 1.0f;
        wetTailGain = 1.0f;
        inputEnvelope = 0.0f;
        inputSilenceSamples = 0;
    }
    void releaseResources() override {}

    void processBlock (AudioBuffer<float>& buf, MidiBuffer&) override
    {
        ScopedNoDenormals noDenormals;
        const bool stereo = buf.getNumChannels() > 1, mono = ! stereo || (int) v ("io") == 1;
        const int type = (int) v ("verb"), mod = (int) v ("mod");
        const float ms = (float) sr / 1000.0f;
        const float rt = 0.3f * std::pow (130.0f, v ("decay") / 10.0f);
        const float sizes[] = { 0.7f, 1.35f, 0.85f };
        const float base[] = { 29.7f, 34.3f, 39.1f, 43.7f, 50.3f, 57.1f, 63.7f, 71.9f };
        const float dampC = type == 0 ? 0.55f : type == 1 ? 0.7f : 0.6f;
        float len[8], g[8];
        for (int i = 0; i < 8; ++i)
        {
            len[i] = base[i] * sizes[type] * ms;
            g[i] = std::pow (10.0f, -3.0f * len[i] / (rt * (float) sr));
            // Smooth DECAY changes to avoid abrupt feedback-gain jumps while turning the knob.
            feedbackGain[i].setTargetValue (jlimit (0.0f, 0.995f, g[i]));
        }

        using C = dsp::IIR::ArrayCoefficients<float>;
        for (int c = 0; c < 2; ++c)
        {
            *lo[c].coefficients = C::makeLowShelf (sr, 300.0f, 0.7f, Decibels::decibelsToGain ((v ("low") - 5) * 2.4f));
            *hi[c].coefficients = C::makeHighShelf (sr, 3000.0f, 0.7f, Decibels::decibelsToGain ((v ("high") - 5) * 2.4f));
        }
        const float mix = v ("on") > 0.5f ? v ("mix") / 10.0f : 0.0f;
        dry.setTargetValue (std::cos (mix * MathConstants<float>::halfPi));
        wet.setTargetValue (std::sin (mix * MathConstants<float>::halfPi));
        preT.setTargetValue (1.0f + v ("predelay") * 25.0f * ms);
        const float shim = v ("shimmer") / 10.0f, depth = (mod == 0 ? 0.0f : mod == 1 ? 0.15f : 0.6f) * ms;
        const float win = 80.0f * ms;
        // Let the complete pre-delay content pass, then preserve most of the
        // natural decay before gently fading only the wet output. DECAY sets
        // the main timing; SHIMMER extends the hold and fade for its longer tail.
        const int tailHoldSamples = jmax (1, roundToInt ((rt * 0.90f + v ("predelay") * 0.025f + rt * 0.12f * shim) * (float) sr));
        const int tailFadeSamples = jmax (1, roundToInt (rt * (0.70f + 0.30f * shim) * (float) sr));

        for (int n = 0; n < buf.getNumSamples(); ++n)
        {
            float in[2] = { buf.getSample (0, n), stereo ? buf.getSample (1, n) : buf.getSample (0, n) };
            if (mono) in[0] = in[1] = 0.5f * (in[0] + in[1]);
            // Use a smoothed input envelope so low-level noise does not keep
            // resetting the tail timer. This detector never gates the reverb input.
            const float inputPeak = jmax (std::abs (in[0]), std::abs (in[1]));
            const float inputCoeff = inputPeak > inputEnvelope ? 0.20f : 0.0015f;
            inputEnvelope += inputCoeff * (inputPeak - inputEnvelope);
            if (inputEnvelope > 0.00020f) inputSilenceSamples = 0;
            else if (inputSilenceSamples < std::numeric_limits<int>::max() - 1) ++inputSilenceSamples;
            if (inputSilenceSamples <= tailHoldSamples)
                wetTailGain += (1.0f - wetTailGain) * 0.0015f;
            else
            {
                const float fadeProgress = jlimit (0.0f, 1.0f,
                    (float) (inputSilenceSamples - tailHoldSamples) / (float) tailFadeSamples);
                // Smooth exponential fade: no abrupt endpoint and no feedback reset.
                const float fadeGain = std::exp (-5.0f * fadeProgress);
                wetTailGain = jmin (wetTailGain, fadeGain);
            }
            lfo += MathConstants<float>::twoPi * 0.8f / (float) sr;
            if (lfo > MathConstants<float>::twoPi) lfo -= MathConstants<float>::twoPi;
            const float p = preT.getNextValue();
            float feed[2];
            for (int c = 0; c < 2; ++c)
            {
                // Restore original Release 1 routing into the reverb input.
                pre[c].write (in[c]);
                float s = pre[c].read (p);
                vib[c].write (s);
                if (mod == 2) s = vib[c].read (3.0f * ms + std::sin (lfo * 2 + (float) c) * ms);
                for (int i = 0; i < 3; ++i)
                {
                    const float d = diff[c][i].read ((3.1f + 2.7f * (float) i + 0.4f * (float) c) * ms);
                    const float k = type == 0 ? 0.7f : 0.5f, y = s + d * k;
                    diff[c][i].write (y); s = d - y * k;
                }
                if (type == 2) // spring: dispersive allpass chain gives the "boing"
                    for (int i = 0; i < 40; ++i) { const float y = -0.62f * s + apx[c][i] + 0.62f * apy[c][i]; apx[c][i] = s; apy[c][i] = y; s = y; }
                feed[c] = s;
            }
            float r[8], sum = 0, out[2] = {};
            for (int i = 0; i < 8; ++i)
            {
                const float x = fdn[i].read (len[i] + depth * (1.0f + std::sin (lfo + (float) i)));
                damp[i] += dampC * (x - damp[i]);
                r[i] = damp[i] * feedbackGain[i].getNextValue(); sum += r[i];
                out[i & 1] += (i & 2 ? -0.5f : 0.5f) * x;
            }
            for (int i = 0; i < 8; ++i) fdn[i].write (feed[i & 1] * 0.35f + r[i] - sum * 0.25f);

            // Advance the pitch-shifter phase once per sample.
            phase += 1.0f / win; if (phase >= 1) phase -= 1;
            float shimmerOut[2] {};
            for (int c = 0; c < 2; ++c)
            {
                // Dedicated SHIMMER feedback memory: it never enters the DECAY FDN.
                const float shimmerReturn = shimmerLoop[c].read (300.0f * ms);
                pitch[c].write (out[c] + shimmerReturn);
                float up = 0;
                for (float o : { 0.0f, 0.5f })
                {
                    const float q = std::fmod (phase + o, 1.0f);
                    up += pitch[c].read (1.0f + (1 - q) * win) * std::sin (MathConstants<float>::pi * q);
                }
                shimmerOut[c] = up;
                shimmerLoop[c].write (std::tanh (up) * 0.40f);
            }
            const float dg = dry.getNextValue(), wg = wet.getNextValue();
            float w[2];
            for (int c = 0; c < 2; ++c)
            {
                const float shimmerWet = shimmerOut[c] * shim * 0.65f;
                w[c] = hi[c].processSample (lo[c].processSample (out[c] + shimmerWet)) * wetTailGain;
            }
            if (mono) w[0] = w[1] = 0.5f * (w[0] + w[1]);
            // Linked stereo peak control: instant attack, smooth release. This keeps
            // extreme DECAY/SHIMMER settings from sending clipped peaks into the DAW.
            const float mixedL = in[0] * dg + w[0] * wg;
            const float mixedR = in[1] * dg + w[1] * wg;
            const float peak = jmax (std::abs (mixedL), std::abs (mixedR));
            const float targetGain = peak > 0.95f ? 0.95f / peak : 1.0f;
            if (targetGain < limiterGain) limiterGain = targetGain;
            else limiterGain += 0.001f * (1.0f - limiterGain);
            for (int c = 0; c < buf.getNumChannels(); ++c)
                buf.setSample (c, n, (c == 0 ? mixedL : mixedR) * limiterGain);
        }
    }

    AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    const String getName() const override { return "Thremoon"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 40.0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const String getProgramName (int) override { return {}; }
    void changeProgramName (int, const String&) override {}
    void getStateInformation (MemoryBlock& m) override { if (auto x = apvts.copyState().createXml()) copyXmlToBinary (*x, m); }
    void setStateInformation (const void* d, int n) override
    {
        if (auto x = getXmlFromBinary (d, n)) if (x->hasTagName ("THREMOON")) apvts.replaceState (ValueTree::fromXml (*x));
    }
};

struct Switch3 : Component
{
    float pos = 0; int index = 0; String title; StringArray names; bool labelsLeft = false;
    ParameterAttachment att;
    Switch3 (RangedAudioParameter& p, String t, bool left) : title (t), names (p.getAllValueStrings()), labelsLeft (left),
        att (p, [this] (float x) { index = roundToInt (x); }) { att.sendInitialUpdate(); pos = (float) index; }
    void mouseDown (const MouseEvent& e) override { att.setValueAsCompleteGesture ((float) jlimit (0, 2, roundToInt ((e.y - 35.0f) / 29.0f))); }
    void mouseDrag (const MouseEvent& e) override { mouseDown (e); }
    void paint (Graphics& g) override
    {
        // Faceplate, physical knob artwork and all indicators share one scaled
        // 900x900 coordinate system so resizing cannot separate the controls.
        const float scale = jmin ((float) getWidth() / 900.0f,
                                  (float) getHeight() / 900.0f);
        const float offsetX = (getWidth() - 900.0f * scale) * 0.5f;
        const float offsetY = (getHeight() - 900.0f * scale) * 0.5f;
        Graphics::ScopedSaveState saved (g);
        g.addTransform (AffineTransform::translation (offsetX, offsetY).scaled (scale));

        static const Image originalArtwork = ImageCache::getFromMemory
            (BinaryData::ThreemoonInterface_jpg, BinaryData::ThreemoonInterface_jpgSize);
        if (originalArtwork.isValid())
            g.drawImage (originalArtwork, Rectangle<float> (0.0f, 0.0f, 900.0f, 900.0f));
        else
        {
            g.fillAll (Colours::black);
            g.setColour (Colours::white);
            g.drawFittedText ("Threemoon artwork could not be loaded", Rectangle<int> (0, 0, 900, 900),
                              Justification::centred, 1);
        }

        // Decode the exact transparent knob artwork bundled in Assets.
        static const Image knobArtwork = [] ()
        {
            MemoryOutputStream decoded;
            const auto encoded = String::fromUTF8 (BinaryData::ThreemoonKnob_webp_b64,
                                                    BinaryData::ThreemoonKnob_webp_b64Size);
            if (! Base64::convertFromBase64 (decoded, encoded))
                return Image {};
            return ImageFileFormat::loadFrom (decoded.getData(), decoded.getDataSize());
        } ();

        const float knobCentres[6][2] = {
            { 178.0f, 216.0f }, { 178.0f, 416.0f }, { 354.0f, 365.0f },
            { 533.0f, 365.0f }, { 700.0f, 420.0f }, { 700.0f, 216.0f }
        };
        if (knobArtwork.isValid())
        {
            constexpr float knobSize = 164.0f;
            const float imageScale = knobSize / (float) knobArtwork.getWidth();
            for (int i = 0; i < 6; ++i)
            {
                const float cx = knobCentres[i][0], cy = knobCentres[i][1];
                const float p = jlimit (0.0f, 1.0f, amp.v (knobIds[i]) / 10.0f);
                // The uploaded indicator starts at 5 o'clock. Rotate it through
                // the 7-to-5 o'clock sweep as the parameter moves from min to max.
                const float rotation = MathConstants<float>::halfPi
                                     + p * MathConstants<float>::pi * 1.5f;
                const auto transform = AffineTransform::translation
                    (-knobArtwork.getWidth() * 0.5f, -knobArtwork.getHeight() * 0.5f)
                    .scaled (imageScale)
                    .rotated (rotation)
                    .translated (cx, cy);
                g.drawImageTransformed (knobArtwork, transform, false);
            }
        }

        // Live status LEDs remain aligned to their artwork positions.
        led (g, 193.0f, 594.0f, amp.favOn());
        led (g, 713.0f, 594.0f, amp.v ("on") > 0.5f);
    }
};

struct Foot : Component, Timer
{
    std::function<void()> tap, hold; bool held = false;
    void mouseDown (const MouseEvent&) override
    {
        held = false;
        if (hold != nullptr) startTimer (800);
        repaint();
    }
    void mouseUp (const MouseEvent&) override
    {
        stopTimer();
        if (! held && tap != nullptr) tap();
        repaint();
    }
    void timerCallback() override
    {
        stopTimer();
        held = true;
        if (hold != nullptr) hold();
        repaint();
    }
    void paint (Graphics& g) override
    {
        auto r = getLocalBounds().toFloat().reduced (5.0f);
        auto ring = r.reduced (2.0f);
        g.setColour (Colour (0xff090c12)); g.fillEllipse (r);
        g.setGradientFill (ColourGradient (Colour (0xfff4f6f8), ring.getX(), ring.getY(),
                                           Colour (0xff666e77), ring.getRight(), ring.getBottom(), true));
        g.fillEllipse (ring);
        g.setColour (Colour (0xff333a43)); g.drawEllipse (ring.reduced (3.0f), 3.0f);
        auto inner = ring.reduced (10.0f);
        g.setGradientFill (ColourGradient (Colour (0xfffafbfc), inner.getX(), inner.getY(),
                                           Colour (0xff929aa2), inner.getRight(), inner.getBottom(), true));
        g.fillEllipse (inner);
        g.setColour (Colour (0xff5c646d)); g.drawEllipse (inner.reduced (3.0f), 2.0f);
        if (isMouseButtonDown()) { g.setColour (Colours::black.withAlpha (0.16f)); g.fillEllipse (inner.reduced (5.0f)); }
    }
};

struct Look : LookAndFeel_V4
{
    void drawRotarySlider (Graphics& g, int x, int y, int w, int h, float p, float a, float b, Slider& slider) override
    {
        auto r = Rectangle<float> ((float) x, (float) y, (float) w, (float) h).reduced (8.0f);
        auto c = r.getCentre();
        Path scalloped;
        for (int i = 0; i <= 120; ++i)
        {
            const float t = MathConstants<float>::twoPi * (float) i / 120.0f;
            const float radius = 0.965f + 0.035f * std::cos (t * 10.0f);
            Point<float> q (c.x + std::cos (t) * r.getWidth() * 0.5f * radius,
                            c.y + std::sin (t) * r.getHeight() * 0.5f * radius);
            if (i == 0) scalloped.startNewSubPath (q); else scalloped.lineTo (q);
        }
        scalloped.closeSubPath();
        g.setColour (Colour (0xff05070b)); g.fillPath (scalloped);
        g.setColour (Colour (0xff252b34)); g.strokePath (scalloped, PathStrokeType (3.0f));
        auto rim = r.reduced (9.0f);
        g.setGradientFill (ColourGradient (Colour (0xff4a515b), rim.getX(), rim.getY(),
                                           Colour (0xff080b10), rim.getRight(), rim.getBottom(), false));
        g.fillEllipse (rim);
        auto face = r.reduced (27.0f);
        g.setGradientFill (ColourGradient (Colour (0xfff3f4f5), face.getX(), face.getY(),
                                           Colour (0xffaeb4ba), face.getRight(), face.getBottom(), true));
        g.fillEllipse (face);
        g.setColour (Colour (0xff858c93)); g.drawEllipse (face.reduced (1.5f), 1.4f);
        // Keep the silver centre smooth like the reference pedal (no radial spokes).
        g.setColour (Colour (0xffffffff).withAlpha (0.16f));
        g.drawEllipse (face.reduced (5.0f), 1.0f);


        // One short white position marker on the black outer grip.
        const float angle = a + p * (b - a);
        const float markerRadius = r.getWidth() * 0.435f;
        Point<float> markerCentre (c.x + std::cos (angle) * markerRadius,
                                   c.y + std::sin (angle) * markerRadius);
        Path markerShadow;
        markerShadow.addRoundedRectangle (-3.7f, -10.7f, 7.4f, 21.4f, 1.8f);
        markerShadow.applyTransform (AffineTransform::rotation (angle + MathConstants<float>::halfPi,
                                                                markerCentre.x, markerCentre.y));
        g.setColour (Colour (0xff05070b));
        g.fillPath (markerShadow);

        Path marker;
        marker.addRoundedRectangle (-2.5f, -9.5f, 5.0f, 19.0f, 1.4f);
        marker.applyTransform (AffineTransform::rotation (angle + MathConstants<float>::halfPi,
                                                          markerCentre.x, markerCentre.y));
        g.setColour (Colours::white);
        g.fillPath (marker);
    }
};

struct Editor : AudioProcessorEditor, Timer
{
    Amp& amp; Look look;
    Slider knobs[6]; OwnedArray<APVTS::SliderAttachment> links;
    Switch3 verb, io, mod; Foot fav, on;
    TextButton load { "LOAD PRESET" }, save { "SAVE PRESET" };
    std::unique_ptr<FileChooser> chooser;
    File folder = File::getSpecialLocation (File::userDocumentsDirectory).getChildFile ("Thremoon Presets");
    File shimmerFolder = folder.getChildFile ("SHIMMER");
    StringArray shimmerLayerNames { "ANGELIC", "FLOATING", "ATMOSPHERIC", "DARK", "CINEMATIC", "CRACKLING TEXTURE", "GRAINS", "TEXTURES", "DRONES" };
    StringArray shimmerLayerIds { "shimmer_angelic", "shimmer_floating", "shimmer_atmospheric", "shimmer_dark", "shimmer_cinematic", "shimmer_crackling", "shimmer_grains", "shimmer_textures", "shimmer_drones" };
    std::unique_ptr<FileChooser> shimmerChooser;


    Editor (Amp& a) : AudioProcessorEditor (a), amp (a), verb (*a.apvts.getParameter ("verb"), "VERB", true),
        io (*a.apvts.getParameter ("io"), "I/O", false), mod (*a.apvts.getParameter ("mod"), "MOD", false)
    {
        setLookAndFeel (&look);
        // Enable the native bottom-right corner drag handle for resizing.
        setResizable (true, true);
        setResizeLimits (600, 600, 1440, 1440);
        if (auto* constrainer = getConstrainer()) constrainer->setFixedAspectRatio (1.0);
        // Invisible interaction regions are centred on the six knobs already
        // printed in the supplied faceplate artwork. No replacement knob graphics
        // are painted on top of the artwork.
        const Rectangle<int> bounds[] = {
            { 100, 140, 155, 155 }, { 100, 340, 155, 155 }, { 277, 287, 155, 155 },
            { 455, 287, 155, 155 }, { 622, 342, 155, 155 }, { 622, 140, 155, 155 }
        };
        for (int i = 0; i < 6; ++i)
        {
            knobs[i].setSliderStyle (Slider::RotaryHorizontalVerticalDrag);
            // Set the rotary sweep explicitly: minimum at 7 o'clock, maximum at 5 o'clock.
            knobs[i].setRotaryParameters (MathConstants<float>::pi * (2.0f / 3.0f),
                                          MathConstants<float>::pi * (7.0f / 3.0f), true);
            knobs[i].setTextBoxStyle (Slider::NoTextBox, false, 0, 0);
            knobs[i].setPopupDisplayEnabled (true, false, this);
            addAndMakeVisible (knobs[i]); knobs[i].setBounds (bounds[i]);
            // The artwork already contains the physical knobs. Keep this Slider
            // as an invisible hit target so it controls the parameter without
            // painting a second knob over the supplied faceplate.
            knobs[i].setAlpha (0.0f);
            links.add (new APVTS::SliderAttachment (a.apvts, knobIds[i], knobs[i]));
        }
        for (Component* c : std::initializer_list<Component*> { &verb, &mod, &fav, &on, &load, &save })
        {
            addAndMakeVisible (c);
            // The switch, footswitch and preset artwork is also printed on
            // the faceplate. These components remain interactive hit targets only.
            c->setAlpha (0.0f);
        }
        io.setVisible (false);
        fav.tap = [this] { amp.favTap(); };
        fav.hold = [this] { amp.favHold(); };
        on.tap = [this] { amp.set ("on", amp.v ("on") > 0.5f ? 0.0f : 1.0f); };
        load.onClick = [this] { presetList(); };
        knobs[4].addMouseListener (this, false);

        save.onClick = [this] { choose (true); };
        setSize (900, 900); startTimerHz (60);
    }
    ~Editor() override { setLookAndFeel (nullptr); }

    void resized() override
    {
        // Scale every child control from the same square 900x900 coordinate
        // system used by the faceplate. Letterbox only if a host ignores the
        // fixed-aspect-ratio constraint; never let controls drift from artwork.
        const float scale = jmin ((float) getWidth() / 900.0f,
                                  (float) getHeight() / 900.0f);
        const int offsetX = roundToInt ((getWidth() - 900.0f * scale) * 0.5f);
        const int offsetY = roundToInt ((getHeight() - 900.0f * scale) * 0.5f);
        auto scaled = [scale, offsetX, offsetY] (Rectangle<int> r)
        {
            return Rectangle<int> (offsetX + roundToInt (r.getX() * scale),
                                   offsetY + roundToInt (r.getY() * scale),
                                   roundToInt (r.getWidth() * scale),
                                   roundToInt (r.getHeight() * scale));
        };
        // Invisible interaction regions are centred on the six knobs already
        // printed in the supplied faceplate artwork. No replacement knob graphics
        // are painted on top of the artwork.
        const Rectangle<int> bounds[] = {
            { 100, 140, 155, 155 }, { 100, 340, 155, 155 }, { 277, 287, 155, 155 },
            { 455, 287, 155, 155 }, { 622, 342, 155, 155 }, { 622, 140, 155, 155 }
        };
        for (int i = 0; i < 6; ++i) knobs[i].setBounds (scaled (bounds[i]));
        verb.setBounds (scaled ({ 298, 112, 145, 125 }));
        mod.setBounds (scaled ({ 453, 112, 175, 125 }));
        fav.setBounds (scaled ({ 133, 643, 115, 115 }));
        on.setBounds (scaled ({ 655, 643, 115, 115 }));
        load.setBounds (scaled ({ 55, 835, 155, 32 }));
        save.setBounds (scaled ({ 690, 835, 155, 32 }));
        repaint();
    }


    void mouseDown (const MouseEvent& e) override
    {
        if (e.mods.isRightButtonDown() && e.eventComponent == &knobs[4])
            showShimmerMenu();
    }
    void showShimmerMenu()
    {
        PopupMenu menu;
        menu.addSectionHeader ("SHIMMER SOUND BUILDER");
        for (int i = 0; i < shimmerLayerNames.size(); ++i)
            menu.addItem (i + 1, shimmerLayerNames[i], true, amp.v (shimmerLayerIds[i]) > 0.5f);
        menu.addSeparator();
        menu.addItem (100, "SAVE CUSTOM PRESET...");
        menu.addItem (101, "MANAGE MY PRESETS...");
        menu.showMenuAsync (PopupMenu::Options().withTargetComponent (knobs[4]),
            [this] (int result)
            {
                if (result >= 1 && result <= shimmerLayerIds.size())
                {
                    const auto id = shimmerLayerIds[result - 1];
                    amp.set (id, amp.v (id) > 0.5f ? 0.0f : 1.0f);
                    showShimmerMenu();
                }
                else if (result == 100) saveShimmerPreset();
                else if (result == 101) manageShimmerPresets();
            });
    }
    String shimmerPresetXml (const String& presetName) const
    {
        XmlElement xml ("SHIMMER_PRESET");
        xml.setAttribute ("name", presetName);
        for (const auto& id : shimmerLayerIds)
            xml.setAttribute (id, amp.v (id) > 0.5f ? 1 : 0);
        return xml.toString();
    }
    void saveShimmerPreset()
    {
        shimmerFolder.createDirectory();
        shimmerChooser = std::make_unique<FileChooser> ("Save SHIMMER custom preset",
            shimmerFolder.getChildFile ("Drones Textures Grains.thremoonshimmer"),
            "*.thremoonshimmer");
        shimmerChooser->launchAsync (FileBrowserComponent::saveMode | FileBrowserComponent::canSelectFiles
                                      | FileBrowserComponent::warnAboutOverwriting,
            [this] (const FileChooser& fc)
            {
                auto file = fc.getResult();
                if (file == File()) return;
                file = file.withFileExtension ("thremoonshimmer");
                if (! file.replaceWithText (shimmerPresetXml (file.getFileNameWithoutExtension())))
                    AlertWindow::showMessageBoxAsync (MessageBoxIconType::WarningIcon,
                        "SHIMMER preset", "Could not save the custom preset.");
            });
    }
    void loadShimmerPreset (const File& file)
    {
        auto xml = parseXML (file);
        if (xml == nullptr || ! xml->hasTagName ("SHIMMER_PRESET")) return;
        for (const auto& id : shimmerLayerIds)
            if (xml->hasAttribute (id))
                amp.set (id, (float) xml->getIntAttribute (id));
    }
    void manageShimmerPresets()
    {
        shimmerFolder.createDirectory();
        PopupMenu menu;
        menu.addSectionHeader ("MY SHIMMER PRESETS");
        const auto files = shimmerFolder.findChildFiles (File::findFiles, false, "*.thremoonshimmer");
        if (files.isEmpty())
            menu.addItem ("No saved custom presets", false, false, [] {});
        else
            for (const auto& file : files)
            {
                menu.addItem ("LOAD: " + file.getFileNameWithoutExtension(),
                    [this, file] { loadShimmerPreset (file); });
                menu.addItem ("DELETE: " + file.getFileNameWithoutExtension(),
                    [file] { file.deleteFile(); });
            }
        menu.showMenuAsync (PopupMenu::Options().withTargetComponent (knobs[4]));
    }

    void loadText (const String& s) { if (amp.restore (s)) amp.apvts.state.setProperty ("favOn", false, nullptr); }
    void presetList()
    {
        PopupMenu m; m.addSectionHeader ("Factory");
        struct P { const char* name; float d, pd, lo, hi, sh, mix; int verb, mod; };
        for (auto p : { P { "Studio Plate", 4, 1, 4, 4, 0, 3, 0, 0 }, P { "Big Room", 6, 3, 5, 5, 0, 4, 1, 1 },
                        P { "Vintage Spring", 4, 0, 4, 6, 0, 3.5f, 2, 0 }, P { "Angel Cloud", 9, 4, 4, 6, 8, 6, 1, 2 } })
            m.addItem (p.name, [this, p]
            {
                const float x[] = { p.d, p.pd, p.lo, p.hi, p.sh, p.mix, (float) p.verb, (float) p.mod };
                for (int i = 0; i < 8; ++i) amp.set (soundIds[i], x[i]);
                amp.apvts.state.setProperty ("favOn", false, nullptr);
            });
        m.addSectionHeader ("My presets");
        for (auto f : folder.findChildFiles (File::findFiles, false, "*.thremoon"))
            m.addItem (f.getFileNameWithoutExtension(), [this, f] { loadText (f.loadFileAsString()); });
        m.addSeparator(); m.addItem ("Browse...", [this] { choose (false); });
        m.showMenuAsync (PopupMenu::Options().withTargetComponent (load));
    }
    void choose (bool saving)
    {
        folder.createDirectory();
        chooser = std::make_unique<FileChooser> ("Preset", folder, "*.thremoon");
        const int flags = saving ? FileBrowserComponent::saveMode | FileBrowserComponent::warnAboutOverwriting : FileBrowserComponent::openMode;
        chooser->launchAsync (flags | FileBrowserComponent::canSelectFiles, [this, saving] (const FileChooser& fc)
        {
            auto f = fc.getResult();
            if (f == File()) return;
            if (! saving) loadText (f.loadFileAsString());
            else if (! f.withFileExtension ("thremoon").replaceWithText (amp.snapshot()))
                AlertWindow::showMessageBoxAsync (MessageBoxIconType::WarningIcon, "Preset", "Could not save the file.");
        });
    }
    void timerCallback() override
    {
        for (auto* s : { &verb, &mod })
        {
            const float target = (float) s->index;
            s->pos += (target - s->pos) * 0.24f;
            if (std::abs (target - s->pos) < 0.001f) s->pos = target;
            s->repaint();
        }
        repaint();
    }
    void led (Graphics& g, float x, float y, bool lit)
    {
        // Red indicator with a soft red halo while active.
        if (lit)
        {
            g.setColour (Colour (0xffff101c).withAlpha (0.10f)); g.fillEllipse (x - 27, y - 27, 54, 54);
            g.setColour (Colour (0xffff1824).withAlpha (0.18f)); g.fillEllipse (x - 21, y - 21, 42, 42);
            g.setColour (Colour (0xffff2028).withAlpha (0.30f)); g.fillEllipse (x - 15, y - 15, 30, 30);
        }
        g.setColour (lit ? Colour (0xffff202b) : Colour (0xff542027));
        g.fillEllipse (x - 9, y - 9, 18, 18);
        g.setColour (lit ? Colour (0xffffb0b5) : Colour (0xff82434a).withAlpha (0.45f));
        g.drawEllipse (x - 9, y - 9, 18, 18, 1.0f);
        if (lit)
        {
            g.setColour (Colour (0xffffe2e4).withAlpha (0.75f));
            g.fillEllipse (x - 4.0f, y - 5.0f, 5.0f, 4.0f);
        }
    }
    void paint (Graphics& g) override
    {
        // Use the exact supplied 900x900 pedal artwork as the faceplate.
        static const Image originalArtwork = ImageCache::getFromMemory
            (BinaryData::ThreemoonInterface_jpg, BinaryData::ThreemoonInterface_jpgSize);
        if (originalArtwork.isValid())
            g.drawImage (originalArtwork, Rectangle<float> (0.0f, 0.0f, 900.0f, 900.0f));
        else
        {
            g.fillAll (Colours::black);
            g.setColour (Colours::white);
            g.drawFittedText ("Threemoon artwork could not be loaded", getLocalBounds(),
                              Justification::centred, 1);
        }

        const float scale = (float) getWidth() / 900.0f;
        Graphics::ScopedSaveState saved (g);
        g.addTransform (AffineTransform::scale (scale));
        // Animate the position markers on the six physical knobs printed in
        // the artwork. The slider components themselves are invisible hit areas,
        // so no second knob is ever drawn over the supplied faceplate.
        const float knobCentres[6][2] = {
            { 178.0f, 216.0f }, { 178.0f, 416.0f }, { 354.0f, 365.0f },
            { 533.0f, 365.0f }, { 700.0f, 420.0f }, { 700.0f, 216.0f }
        };
        for (int i = 0; i < 6; ++i)
        {
            const float cx = knobCentres[i][0], cy = knobCentres[i][1];
            // Hide the artwork's fixed twelve-o'clock index line, then redraw
            // that same style of index at the live parameter angle.
            g.setColour (Colour (0xff10141b));
            g.fillRoundedRectangle (cx - 3.2f, cy - 91.0f, 6.4f, 27.0f, 2.0f);
            const float p = amp.v (knobIds[i]) / 10.0f;
            const float angle = MathConstants<float>::pi * (2.0f / 3.0f)
                              + p * MathConstants<float>::pi * (5.0f / 3.0f);
            const Point<float> inner (cx + std::cos (angle) * 62.0f,
                                      cy + std::sin (angle) * 62.0f);
            const Point<float> outer (cx + std::cos (angle) * 80.0f,
                                      cy + std::sin (angle) * 80.0f);
            g.setColour (Colour (0xff05070b));
            g.drawLine ({ inner, outer }, 7.0f);
            g.setColour (Colours::white);
            g.drawLine ({ inner, outer }, 4.0f);
        }

        // Reflect the live favourite and bypass states over the artwork LEDs.
        led (g, 193.0f, 594.0f, amp.favOn());
        led (g, 713.0f, 594.0f, amp.v ("on") > 0.5f);
    }
};

AudioProcessorEditor* Amp::createEditor() { return new Editor (*this); }
AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new Amp(); }