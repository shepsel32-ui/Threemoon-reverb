#include <JuceHeader.h>
using namespace juce;
using APVTS = AudioProcessorValueTreeState;

static const char* knobIds[] = { "decay", "predelay", "low", "high", "shimmer", "mix" };
static const char* knobNames[] = { "DECAY", "PRE-DELAY", "LOW", "HIGH", "SHIMMER", "MIX" };
static const char* soundIds[] = { "decay", "predelay", "low", "high", "shimmer", "mix", "verb", "mod" };

static APVTS::ParameterLayout layout()
{
    APVTS::ParameterLayout l;
    const float def[] = { 4, 1, 5, 5, 0, 3 };
    for (int i = 0; i < 6; ++i) l.add (std::make_unique<AudioParameterFloat> (ParameterID { knobIds[i], 1 }, knobNames[i], 0.0f, 10.0f, def[i]));
    l.add (std::make_unique<AudioParameterChoice> (ParameterID { "verb", 1 }, "Verb", StringArray { "Plate", "Room", "Spring" }, 0));
    l.add (std::make_unique<AudioParameterChoice> (ParameterID { "io", 1 }, "I/O", StringArray { "Auto", "Mono", "Stereo" }, 0));
    l.add (std::make_unique<AudioParameterChoice> (ParameterID { "mod", 1 }, "Mod", StringArray { "Off", "Light", "Deep" }, 0));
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
    DelayLine pre[2], vib[2], fdn[8], diff[2][3], pitch[2];
    float damp[8] {}, apx[2][40] {}, apy[2][40] {}, fb[2] {}, lfo = 0, phase = 0;
    dsp::IIR::Filter<float> lo[2], hi[2];
    SmoothedValue<float> dry, wet, preT;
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
        if (favOn()) { restore (s["prev"].toString()); s.setProperty ("favOn", false, nullptr); }
        else if (s.hasProperty ("fav")) { s.setProperty ("prev", snapshot(), nullptr); restore (s["fav"].toString()); s.setProperty ("favOn", true, nullptr); }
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
            pre[c].size (sr * 0.3); vib[c].size (sr * 0.02); pitch[c].size (sr * 0.1);
            for (int i = 0; i < 3; ++i) diff[c][i].size (sr * 0.02);
            lo[c].reset(); hi[c].reset(); fb[c] = 0;
        }
        for (auto& f : fdn) f.size (sr * 0.12);
        zeromem (damp, sizeof (damp)); zeromem (apx, sizeof (apx)); zeromem (apy, sizeof (apy));
        dry.reset (sr, 0.03); wet.reset (sr, 0.03); preT.reset (sr, 0.1);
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
        for (int i = 0; i < 8; ++i) { len[i] = base[i] * sizes[type] * ms; g[i] = std::pow (10.0f, -3.0f * len[i] / (rt * (float) sr)); }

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

        for (int n = 0; n < buf.getNumSamples(); ++n)
        {
            float in[2] = { buf.getSample (0, n), stereo ? buf.getSample (1, n) : buf.getSample (0, n) };
            if (mono) in[0] = in[1] = 0.5f * (in[0] + in[1]);
            lfo += MathConstants<float>::twoPi * 0.8f / (float) sr;
            if (lfo > MathConstants<float>::twoPi) lfo -= MathConstants<float>::twoPi;
            const float p = preT.getNextValue();
            float feed[2];
            for (int c = 0; c < 2; ++c)
            {
                pre[c].write (in[c] + fb[c]);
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
                r[i] = damp[i] * g[i]; sum += r[i];
                out[i & 1] += (i & 2 ? -0.5f : 0.5f) * x;
            }
            for (int i = 0; i < 8; ++i) fdn[i].write (feed[i & 1] * 0.35f + r[i] - sum * 0.25f);

            phase += 1.0f / win; if (phase >= 1) phase -= 1;
            for (int c = 0; c < 2; ++c)
            {
                pitch[c].write (out[c]);
                float up = 0;
                for (float o : { 0.0f, 0.5f })
                {
                    const float q = std::fmod (phase + o, 1.0f);
                    up += pitch[c].read (1.0f + (1 - q) * win) * std::sin (MathConstants<float>::pi * q);
                }
                fb[c] = std::tanh (up) * shim * 0.4f;
            }
            const float dg = dry.getNextValue(), wg = wet.getNextValue();
            float w[2];
            for (int c = 0; c < 2; ++c) w[c] = hi[c].processSample (lo[c].processSample (out[c]));
            if (mono) w[0] = w[1] = 0.5f * (w[0] + w[1]);
            for (int c = 0; c < buf.getNumChannels(); ++c) buf.setSample (c, n, in[c] * dg + w[c] * wg);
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
    float pos = 0; int index = 0; String title; StringArray names;
    ParameterAttachment att;
    Switch3 (RangedAudioParameter& p, String t) : title (t), names (p.getAllValueStrings()),
        att (p, [this] (float x) { index = roundToInt (x); }) { att.sendInitialUpdate(); pos = (float) index; }
    void mouseDown (const MouseEvent& e) override { att.setValueAsCompleteGesture ((float) jlimit (0, 2, (e.y - 24) / 28)); }
    void mouseDrag (const MouseEvent& e) override { mouseDown (e); }
    void paint (Graphics& g) override
    {
        g.setColour (Colour (0xfff3e6c8)); g.setFont (15.0f);
        g.drawText (title, 0, 0, getWidth(), 20, Justification::centred);
        for (int i = 0; i < 3; ++i)
        {
            g.setColour (Colour (0xfff3e6c8).withAlpha (i == index ? 1.0f : 0.45f));
            g.drawText (names[i], 62, 24 + i * 28, 70, 28, Justification::centredLeft);
        }
        const Point<float> c (32, 66), tip (32, 38 + pos * 28);
        g.setColour (Colours::grey); g.fillEllipse (Rectangle<float> (34, 34).withCentre (c));
        g.setColour (Colours::silver); g.drawLine ({ c, tip }, 9.0f);
        g.fillEllipse (Rectangle<float> (17, 17).withCentre (tip));
    }
};

struct Foot : Component, Timer
{
    std::function<void()> tap, hold; bool held = false;
    void mouseDown (const MouseEvent&) override { held = false; if (hold) startTimer (800); repaint(); }
    void mouseUp (const MouseEvent&) override { stopTimer(); if (! held && tap) tap(); repaint(); }
    void timerCallback() override { stopTimer(); held = true; if (hold) hold(); }
    void paint (Graphics& g) override
    {
        auto r = getLocalBounds().toFloat().reduced (5.0f);
        auto c = r.getCentre();
        g.setColour (Colour (0xff171b22)); g.fillEllipse (r);
        g.setColour (Colour (0xff858d96)); g.drawEllipse (r.reduced (2.0f), 3.0f);
        auto ring = r.reduced (10.0f);
        g.setColour (Colour (0xffc4cbd1)); g.fillEllipse (ring);
        g.setColour (Colour (0xff555d66)); g.drawEllipse (ring.reduced (3.0f), 2.0f);
        auto cap = ring.reduced (12.0f);
        g.setColour (Colour (0xffd9dee3)); g.fillEllipse (cap);
        g.setColour (Colour (0xfff4f6f8)); g.drawEllipse (cap.reduced (2.0f), 1.5f);
        if (isMouseButtonDown())
        {
            g.setColour (Colour (0xff68727c).withAlpha (0.45f));
            g.fillEllipse (cap.reduced (4.0f));
        }
    }
};

struct Look : LookAndFeel_V4
{
    void drawRotarySlider (Graphics& g, int x, int y, int w, int h, float p, float a, float b, Slider&) override
    {
        auto r = Rectangle<float> ((float) x, (float) y, (float) w, (float) h).reduced (8.0f);
        auto c = r.getCentre();
        g.setColour (Colour (0xff080b12)); g.fillEllipse (r);
        g.setColour (Colour (0xff303640)); g.drawEllipse (r.reduced (2.0f), 2.0f);
        auto inner = r.reduced (17.0f);
        g.setColour (Colour (0xffaeb5bd)); g.fillEllipse (inner);
        g.setColour (Colour (0xffe5e8eb)); g.drawEllipse (inner.reduced (2.0f), 1.5f);
        g.setColour (Colour (0xff7f8992));
        for (int i = 0; i < 12; ++i)
        {
            const float angle = MathConstants<float>::twoPi * (float) i / 12.0f;
            const float r1 = inner.getWidth() * 0.12f, r2 = inner.getWidth() * 0.43f;
            Point<float> p1 (c.x + std::cos (angle) * r1, c.y + std::sin (angle) * r1);
            Point<float> p2 (c.x + std::cos (angle) * r2, c.y + std::sin (angle) * r2);
            g.drawLine ({ p1, p2 }, 0.7f);
        }
        const float angle = a + p * (b - a);
        Point<float> p1 (c.x + std::cos (angle) * r.getWidth() * 0.32f, c.y + std::sin (angle) * r.getWidth() * 0.32f);
        Point<float> p2 (c.x + std::cos (angle) * r.getWidth() * 0.47f, c.y + std::sin (angle) * r.getWidth() * 0.47f);
        g.setColour (Colours::white); g.drawLine ({ p1, p2 }, 5.0f);
        g.setColour (Colour (0xffd8dde2)); g.fillEllipse (Rectangle<float> (5, 5).withCentre (p2));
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

    Editor (Amp& a) : AudioProcessorEditor (a), amp (a), verb (*a.apvts.getParameter ("verb"), "VERB"),
        io (*a.apvts.getParameter ("io"), "I/O"), mod (*a.apvts.getParameter ("mod"), "MOD")
    {
        setLookAndFeel (&look);
        const Rectangle<int> bounds[] = {
            { 65, 105, 155, 155 }, { 65, 330, 155, 155 }, { 270, 330, 155, 155 },
            { 475, 330, 155, 155 }, { 680, 330, 155, 155 }, { 680, 105, 155, 155 }
        };
        for (int i = 0; i < 6; ++i)
        {
            knobs[i].setSliderStyle (Slider::RotaryHorizontalVerticalDrag);
            knobs[i].setTextBoxStyle (Slider::NoTextBox, false, 0, 0);
            knobs[i].setPopupDisplayEnabled (true, false, this);
            addAndMakeVisible (knobs[i]); knobs[i].setBounds (bounds[i]);
            links.add (new APVTS::SliderAttachment (a.apvts, knobIds[i], knobs[i]));
        }
        for (Component* c : std::initializer_list<Component*> { &verb, &mod, &fav, &on, &load, &save }) addAndMakeVisible (c);
        verb.setBounds (330, 120, 145, 125); mod.setBounds (500, 120, 145, 125);
        io.setVisible (false);
        fav.setBounds (145, 700, 105, 105); on.setBounds (630, 700, 105, 105);
        load.setBounds (65, 830, 175, 38); save.setBounds (640, 830, 175, 38);
        fav.tap = [this] { amp.favTap(); };
        fav.hold = [this] { amp.favHold(); };
        on.tap = [this] { amp.set ("on", amp.v ("on") > 0.5f ? 0.0f : 1.0f); };
        load.onClick = [this] { presetList(); };
        save.onClick = [this] { choose (true); };
        setSize (900, 900); startTimerHz (30);
    }
    ~Editor() override { setLookAndFeel (nullptr); }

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
        for (auto* s : { &verb, &mod }) { s->pos += ((float) s->index - s->pos) * 0.4f; s->repaint(); }
        repaint();
    }
    void led (Graphics& g, float x, float y, bool lit)
    {
        if (lit) { g.setColour (Colour (0xffff7b35).withAlpha (0.28f)); g.fillEllipse (x - 19, y - 19, 38, 38); }
        g.setColour (lit ? Colour (0xffff8a42) : Colour (0xff5a2d20)); g.fillEllipse (x - 9, y - 9, 18, 18);
        g.setColour (Colour (0xffffd0a0).withAlpha (lit ? 0.9f : 0.25f)); g.drawEllipse (x - 9, y - 9, 18, 18, 1.0f);
    }
    void paint (Graphics& g) override
    {
        auto area = getLocalBounds().toFloat();
        ColourGradient blue (Colour (0xff0877df), 0, 0, Colour (0xff0050b5), (float) getWidth(), (float) getHeight(), false);
        blue.addColour (0.45, Colour (0xff0870d2)); blue.addColour (1.0, Colour (0xff00449c));
        g.setGradientFill (blue); g.fillRoundedRectangle (area.reduced (5), 18.0f);
        g.setColour (Colour (0xff55aaff).withAlpha (0.55f)); g.drawRoundedRectangle (area.reduced (7), 16.0f, 3.0f);
        g.setColour (Colour (0xffeaf4ff)); g.setFont (FontOptions (knobNames[0] == nullptr ? 16.0f : 18.0f, Font::bold));
        g.drawText ("DECAY", 65, 265, 155, 30, Justification::centred);
        g.drawText ("PRE-DELAY", 65, 490, 155, 30, Justification::centred);
        g.drawText ("LOW", 270, 490, 155, 30, Justification::centred);
        g.drawText ("HIGH", 475, 490, 155, 30, Justification::centred);
        g.drawText ("SHIMMER", 680, 490, 155, 30, Justification::centred);
        g.drawText ("MIX", 680, 265, 155, 30, Justification::centred);
        g.setFont (FontOptions (42.0f, Font::italic));
        g.drawText ("THREMOON", 250, 600, 400, 58, Justification::centred);
        g.setFont (FontOptions (15.0f, Font::bold));
        g.drawText ("REVERB", 340, 655, 220, 24, Justification::centred);
        g.setFont (FontOptions (18.0f, Font::bold));
        g.drawText ("FAV", 145, 660, 105, 25, Justification::centred);
        g.drawText ("ON", 630, 660, 105, 25, Justification::centred);
        led (g, 197, 690, amp.favOn()); led (g, 682, 690, amp.v ("on") > 0.5f);
    }
};

AudioProcessorEditor* Amp::createEditor() { return new Editor (*this); }
AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new Amp(); }