#include "PluginEditor.h"
#ifdef SINEFORMA_SUITE
 #include "../../Source/SineFormaLook.h"
 #define PAYS_FONT(s)   sf::font (s)
 #define PAYS_FONT_B(s) sf::font (s, true)
#else
 #define PAYS_FONT(s)   juce::FontOptions (s)
 #define PAYS_FONT_B(s) juce::FontOptions (s)
#endif

namespace
{
const juce::Colour kBlack (0xff000000), kWhite (0xffffffff), kGrey (0xff8a8a8a), kDark (0xff262626);
constexpr int kW = 1200, kH = 880;
constexpr double kFmin = 20.0, kFmax = 20000.0, kDbRange = 15.0;
}

// ---------------------------------------------------------------------------
PaysageLook::PaysageLook()
{
    setColour (juce::Label::textColourId, kWhite);
    setColour (juce::TextButton::textColourOffId, kWhite);
    setColour (juce::TextButton::textColourOnId, kBlack);
}

void PaysageLook::drawRotarySlider (juce::Graphics& g, int x, int y, int w, int h, float pos, float a0, float a1, juce::Slider& s)
{
#ifdef SINEFORMA_SUITE
    { sf::drawNagraKnob (g, x, y, w, h, pos, a0, a1, s.getMinimum() < 0.0 && s.getMaximum() > 0.0, kWhite, kBlack, kGrey, s.isEnabled()); return; }
#endif
    const float d = (float) std::min (w, h) - 6.0f;
    const auto c = juce::Rectangle<float> ((float) x, (float) y, (float) w, (float) h).getCentre();
    const auto r = juce::Rectangle<float> (d, d).withCentre (c);
    g.setColour (kBlack);
    g.fillEllipse (r);
    g.setColour (kWhite.withAlpha (s.isEnabled() ? 1.0f : 0.3f));
    g.drawEllipse (r, 2.0f);
    // value arc (from the centre for bipolar knobs)
    const bool bipolar = s.getMinimum() < 0.0 && s.getMaximum() > 0.0;
    const float ang = a0 + pos * (a1 - a0);
    const float ref = bipolar ? (a0 + a1) * 0.5f : a0;
    juce::Path arc;
    arc.addCentredArc (c.x, c.y, d * 0.5f + 5.0f, d * 0.5f + 5.0f, 0.0f, std::min (ref, ang), std::max (ref, ang), true);
    g.strokePath (arc, juce::PathStrokeType (2.0f));
    // pointer
    juce::Path p;
    p.addRoundedRectangle (-1.5f, -d * 0.5f + 6.0f, 3.0f, d * 0.28f, 1.5f);
    g.fillPath (p, juce::AffineTransform::rotation (ang).translated (c.x, c.y));
}

void PaysageLook::drawButtonBackground (juce::Graphics& g, juce::Button& b, const juce::Colour&, bool over, bool)
{
    auto r = b.getLocalBounds().toFloat().reduced (1.5f);
    const bool on = b.getToggleState();
#ifdef SINEFORMA_SUITE
    { g.setColour (on ? kWhite : kBlack); g.fillRect (r); g.setColour (kWhite); g.drawRect (r, over ? 2.5f : 1.5f); return; }
#endif
    g.setColour (on ? kWhite : kBlack);
    g.fillRoundedRectangle (r, r.getHeight() * 0.5f);
    g.setColour (kWhite.withAlpha (over ? 1.0f : 0.8f));
    g.drawRoundedRectangle (r, r.getHeight() * 0.5f, 1.5f);
}

void PaysageLook::drawButtonText (juce::Graphics& g, juce::TextButton& b, bool, bool)
{
    g.setFont (getTextButtonFont (b, b.getHeight()));
    g.setColour (b.getToggleState() ? kBlack : kWhite);
    g.drawFittedText (b.getButtonText(), b.getLocalBounds(), juce::Justification::centred, 1);
}

juce::Font PaysageLook::getTextButtonFont (juce::TextButton&, int h)
{
#ifdef SINEFORMA_SUITE
    return sf::font ((float) std::min (13, h - 8), true);
#endif
    return juce::Font (juce::FontOptions ((float) std::min (15, h - 8)));
}

// ---------------------------------------------------------------------------
SandView::SandView (PaysageProcessor& p) : proc (p)
{
    juce::Random rnd (7);
    grains.resize (14000);
    for (auto& gr : grains)
    {
        // gaussian spread around the curve (Box-Muller)
        const float u1 = std::max (1e-6f, rnd.nextFloat()), u2 = rnd.nextFloat();
        gr.u = rnd.nextFloat();
        gr.v = std::sqrt (-2.0f * std::log (u1)) * std::cos (6.2831853f * u2);
        gr.a = 0.35f + 0.65f * rnd.nextFloat();
    }
    startTimerHz (30);
}

float SandView::xOf (double f) const { return (float) (std::log (f / kFmin) / std::log (kFmax / kFmin)) * (float) getWidth(); }
double SandView::fOf (float x) const { return kFmin * std::pow (kFmax / kFmin, (double) x / (double) std::max (1, getWidth())); }
float SandView::yOf (double db) const
{
    const float h = (float) getHeight();
    if (blind) return h * 0.55f - (float) (db / kDbRange) * h * 0.30f;   // the horizon sits a little low, like a landscape
    return h * 0.5f - (float) (db / kDbRange) * h * 0.45f;
}

void SandView::timerCallback()
{
    // redraw only when something that shapes the picture changed
    juce::String key;
    for (auto* prm : proc.getParameters()) key << juce::String (prm->getValue(), 5) << ",";
    key << getWidth() << "x" << getHeight();
    if (key == lastKey) return;
    lastKey = key;
    blind = proc.apvts.getRawParameterValue ("blind")->load() > 0.5f;
    const auto p = proc.readParams();
    const int W = std::max (1, getWidth());
    curveM.assign ((size_t) W, 0.0f); curveS.assign ((size_t) W, 0.0f);
    const double nyq = proc.sampleRateNow() * 0.5;
    for (int x = 0; x < W; ++x)
    {
        const double f = std::min (fOf ((float) x + 0.5f), nyq * 0.999);
        curveM[(size_t) x] = (float) (20.0 * std::log10 (std::max (std::abs (pays::pathResponse (p, f, false)), 1e-9)));
        curveS[(size_t) x] = (float) (20.0 * std::log10 (std::max (std::abs (pays::pathResponse (p, f, true)), 1e-9)));
    }
    repaint();
}

void SandView::paint (juce::Graphics& g)
{
    g.fillAll (kBlack);
    const int W = getWidth(), H = getHeight();
    if ((int) curveM.size() != W) return;
    const float contrast = proc.apvts.getRawParameterValue ("contrast")->load() / 12.0f;   // -1..1
    // the sand gets lighter towards the treble with Contrast (darker with a negative Contrast)
    auto bright = [&] (float x) { return juce::jlimit (0.25f, 1.0f, 0.78f + contrast * 0.5f * (2.0f * x / (float) W - 1.0f)); };

    if (! blind)
    {
        g.setColour (kDark);
        for (double f : { 100.0, 1000.0, 10000.0 }) g.drawVerticalLine ((int) xOf (f), 0.0f, (float) H);
        g.drawHorizontalLine ((int) yOf (0.0), 0.0f, (float) W);
        g.setColour (kGrey);
        g.setFont (PAYS_FONT (11.0f));
        g.drawText ("100", (int) xOf (100.0) + 3, H - 16, 40, 14, juce::Justification::left);
        g.drawText ("1k", (int) xOf (1000.0) + 3, H - 16, 40, 14, juce::Justification::left);
        g.drawText ("10k", (int) xOf (10000.0) + 3, H - 16, 40, 14, juce::Justification::left);
        g.drawText ("+" + juce::String ((int) kDbRange), 4, 2, 40, 14, juce::Justification::left);
        g.drawText ("-" + juce::String ((int) kDbRange), 4, H - 16, 40, 14, juce::Justification::left);

        bool sDiffers = false;
        for (int x = 0; x < W && ! sDiffers; x += 4) sDiffers = std::abs (curveS[(size_t) x] - curveM[(size_t) x]) > 0.05f;
        for (int pass = sDiffers ? 0 : 1; pass < 2; ++pass)   // Side first (grey), then Mid (white)
        {
            const auto& c = pass == 0 ? curveS : curveM;
            for (size_t i = 0; i < grains.size(); ++i)
            {
                const auto& gr = grains[i];
                if (pass == 0 && (i & 1)) continue;
                const float x = gr.u * (float) (W - 1);
                const float y = yOf (c[(size_t) x]) + gr.v * 3.2f;
                const float a = gr.a * bright (x) * (pass == 0 ? 0.45f : 1.0f) * std::exp (-0.25f * gr.v * gr.v);
                g.setColour (kWhite.withAlpha (a));
                g.fillRect (x, y, 1.4f, 1.4f);
            }
        }
        // band handles
        const auto p = proc.readParams();
        for (int b = 0; b < pays::kMaxBands; ++b)
        {
            if (! p.band[b].on) continue;
            const float x = xOf (p.band[b].freq);
            const float y = yOf (curveM[(size_t) juce::jlimit (0, W - 1, (int) x)]);
            g.setColour (kWhite);
            g.drawEllipse (x - 6.0f, y - 6.0f, 12.0f, 12.0f, 1.5f);
            g.setFont (PAYS_FONT (10.0f));
            g.drawText (juce::String (b + 1), (int) x - 6, (int) y - 22, 12, 12, juce::Justification::centred);
        }
        return;
    }

    // Blind: a landscape. Far ridge = Side, near dune = Mid; sand thins out with depth; no number anywhere.
    juce::Random rnd (11);
    for (int x = 0; x < W; ++x)
    {
        const float yFar = yOf (curveS[(size_t) x] * 0.6f) - (float) H * 0.12f;
        const float yNear = yOf (curveM[(size_t) x]);
        const float br = bright ((float) x);
        // far ridge: a thin, dim crest
        for (int k = 0; k < 4; ++k)
        {
            const float y = yFar + rnd.nextFloat() * 10.0f * (float) k;
            g.setColour (kWhite.withAlpha (0.25f * br * (1.0f - 0.2f * (float) k)));
            g.fillRect ((float) x + rnd.nextFloat(), y, 1.0f, 1.0f);
        }
        // near dune: dense crest, grains sparser further down
        const int count = 36;
        for (int k = 0; k < count; ++k)
        {
            const float depth = -std::log (std::max (1e-4f, rnd.nextFloat())) * 38.0f;
            const float y = yNear + depth;
            if (y > (float) H) continue;
            g.setColour (kWhite.withAlpha (br * (0.25f + 0.75f * std::exp (-depth / 50.0f)) * (0.5f + 0.5f * rnd.nextFloat())));
            g.fillRect ((float) x + rnd.nextFloat(), y, 1.2f, 1.2f);
        }
    }
}

void SandView::mouseDown (const juce::MouseEvent& e)
{
    dragBand = -1;
    if (blind) return;
    const auto p = proc.readParams();
    float best = 14.0f;
    for (int b = 0; b < pays::kMaxBands; ++b)
    {
        if (! p.band[b].on) continue;
        const float x = xOf (p.band[b].freq);
        const float y = yOf (curveM.empty() ? 0.0 : curveM[(size_t) juce::jlimit (0, getWidth() - 1, (int) x)]);
        const float d = e.position.getDistanceFrom ({ x, y });
        if (d < best) { best = d; dragBand = b; }
    }
    if (dragBand >= 0)
        for (auto* n : { "freq", "gain" }) proc.apvts.getParameter (PaysageProcessor::bid (dragBand, n))->beginChangeGesture();
}

void SandView::mouseDrag (const juce::MouseEvent& e)
{
    if (dragBand < 0) return;
    auto* pf = proc.apvts.getParameter (PaysageProcessor::bid (dragBand, "freq"));
    auto* pg = proc.apvts.getParameter (PaysageProcessor::bid (dragBand, "gain"));
    const double f = juce::jlimit (20.0, 20000.0, fOf (e.position.x));
    const double db = juce::jlimit (-12.0, 12.0, (double) (((float) getHeight() * 0.5f - e.position.y) / ((float) getHeight() * 0.45f)) * kDbRange);
    pf->setValueNotifyingHost (pf->convertTo0to1 ((float) f));
    pg->setValueNotifyingHost (pg->convertTo0to1 ((float) db));
}

void SandView::mouseUp (const juce::MouseEvent&)
{
    if (dragBand >= 0)
        for (auto* n : { "freq", "gain" }) proc.apvts.getParameter (PaysageProcessor::bid (dragBand, n))->endChangeGesture();
    dragBand = -1;
}

// ---------------------------------------------------------------------------
PaysageEditor::PaysageEditor (PaysageProcessor& p) : juce::AudioProcessorEditor (p), proc (p), sand (p)
{
    setLookAndFeel (&look);
    addAndMakeVisible (sand);
    for (int i = 0; i < pays::kMaxBands; ++i)
    {
        bandFreq[i] = &addKnob (PaysageProcessor::bid (i, "freq"), "Frequence");
        bandGain[i] = &addKnob (PaysageProcessor::bid (i, "gain"), "Gain");
        bandBal[i]  = &addKnob (PaysageProcessor::bid (i, "bal"), "M / S");
        bandOn[i]   = &addToggle (PaysageProcessor::bid (i, "on"), juce::String (i + 1));
    }
    for (auto& [id, label] : std::vector<std::pair<const char*, const char*>> {
             { "lc_freq", "Low cut" }, { "hc_freq", "High cut" }, { "contrast", "Contrast" }, { "width", "Width" },
             { "rot_angle", "Rotation" }, { "harm_freq", "Frequence" }, { "harm_amt", "Quantite" }, { "harm_decay", "Decroissance" },
             { "tr_focus", "Blur / Focus" }, { "tr_time", "Time" }, { "tr_soft", "Soft" }, { "out", "Sortie" } })
        addKnob (id, label);
    for (auto& [id, label] : std::vector<std::pair<const char*, const char*>> {
             { "lc_on", "On" }, { "hc_on", "On" }, { "transfo", "Transfo" }, { "rot_on", "On" }, { "harm_on", "On" },
             { "tr_on", "On" }, { "tr_phase", "Phase" }, { "blind", "Blind" } })
    {
        auto& t = addToggle (id, label);
        if (juce::String (id) == "blind") blindT = &t;
    }
    for (auto* id : { "mode", "colour", "quality", "rot_mode" }) addChoice (id);
    for (auto* b : { &plus, &minus, &soloM, &soloS }) addAndMakeVisible (*b);
    plus.onClick  = [this] { auto* q = proc.apvts.getParameter ("nbands"); q->setValueNotifyingHost (q->convertTo0to1 (q->convertFrom0to1 (q->getValue()) + 1.0f)); };
    minus.onClick = [this] { auto* q = proc.apvts.getParameter ("nbands"); q->setValueNotifyingHost (q->convertTo0to1 (q->convertFrom0to1 (q->getValue()) - 1.0f)); };
    auto solo = [this] (int which)
    {
        auto* q = proc.apvts.getParameter ("solo");
        const int cur = (int) std::lround (q->convertFrom0to1 (q->getValue()));
        q->setValueNotifyingHost (q->convertTo0to1 ((float) (cur == which ? 0 : which)));
    };
    soloM.onClick = [solo] { solo (1); };
    soloS.onClick = [solo] { solo (2); };
    setSize (kW, kH);
    startTimerHz (15);
    timerCallback();
}

PaysageEditor::~PaysageEditor() { setLookAndFeel (nullptr); }

PaysageEditor::Knob& PaysageEditor::addKnob (const juce::String& id, const juce::String& label)
{
    auto k = std::make_unique<Knob>();
    k->s.setSliderStyle (juce::Slider::RotaryHorizontalVerticalDrag);
    k->s.setTextBoxStyle (juce::Slider::NoTextBox, true, 0, 0);
    k->s.setRotaryParameters (juce::MathConstants<float>::pi * 1.25f, juce::MathConstants<float>::pi * 2.75f, true);
    k->att = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment> (proc.apvts, id, k->s);
    k->name.setText (label, juce::dontSendNotification);
    k->name.setJustificationType (juce::Justification::centred);
    k->name.setFont (PAYS_FONT (13.0f));
    k->value.setJustificationType (juce::Justification::centred);
    k->value.setFont (PAYS_FONT (12.0f));
    k->value.setColour (juce::Label::textColourId, kGrey);
    auto* raw = k.get();
    k->s.onValueChange = [raw] { raw->value.setText (raw->s.getTextFromValue (raw->s.getValue()), juce::dontSendNotification); };
    k->s.onValueChange();
    addAndMakeVisible (k->s); addAndMakeVisible (k->name); addAndMakeVisible (k->value);
    byId[id] = raw;
    knobs.push_back (std::move (k));
    return *raw;
}

PaysageEditor::Toggle& PaysageEditor::addToggle (const juce::String& id, const juce::String& label)
{
    auto t = std::make_unique<Toggle>();
    t->b.setButtonText (label);
    t->b.setClickingTogglesState (true);
    t->att = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment> (proc.apvts, id, t->b);
    addAndMakeVisible (t->b);
    toggles.push_back (std::move (t));
    return *toggles.back();
}

juce::TextButton& PaysageEditor::addChoice (const juce::String& id)
{
    auto b = std::make_unique<juce::TextButton>();
    b->onClick = [this, id] { cycle (id); };
    addAndMakeVisible (*b);
    choices.emplace_back (id, std::move (b));
    return *choices.back().second;
}

void PaysageEditor::cycle (const juce::String& id, int dir)
{
    auto* q = dynamic_cast<juce::AudioParameterChoice*> (proc.apvts.getParameter (id));
    if (q == nullptr) return;
    const int n = q->choices.size();
    const int next = ((q->getIndex() + dir) % n + n) % n;
    q->beginChangeGesture();
    q->setValueNotifyingHost (q->convertTo0to1 ((float) next));
    q->endChangeGesture();
}

void PaysageEditor::refreshTexts()
{
    for (auto& [id, b] : choices)
        if (auto* q = dynamic_cast<juce::AudioParameterChoice*> (proc.apvts.getParameter (id)))
        {
            juce::String prefix = id == "mode" ? "Phase " : id == "colour" ? "Couleur " : "";
            juce::String txt = prefix + q->getCurrentChoiceName();
            if (blindNow && id == "quality")   // Blind: no numbers, the resolution as dots
            {
                txt = "Resolution ";
                for (int i = 0; i < 5; ++i) txt << juce::String::fromUTF8 (i <= q->getIndex() ? "\u25cf" : "\u25cb");
            }
            b->setButtonText (txt);
        }
    const int solo = (int) std::lround (proc.apvts.getRawParameterValue ("solo")->load());
    soloM.setToggleState (solo == 1, juce::dontSendNotification);
    soloS.setToggleState (solo == 2, juce::dontSendNotification);
}

void PaysageEditor::timerCallback()
{
    refreshTexts();
    const int nb = (int) std::lround (proc.apvts.getRawParameterValue ("nbands")->load());
    const bool bl = proc.apvts.getRawParameterValue ("blind")->load() > 0.5f;
    if (nb != shownBands || bl != blindNow)
    {
        shownBands = nb; blindNow = bl;
        for (auto& k : knobs) k->value.setVisible (! blindNow);   // Blind: no numbers at all
        for (int i = 0; i < pays::kMaxBands; ++i)
            bandOn[i]->b.setButtonText (blindNow ? juce::String::fromUTF8 ("\u25cf") : juce::String (i + 1));
        resized();
        repaint();
    }
}

void PaysageEditor::placeKnob (Knob& k, int cx, int y, int d)
{
    k.name.setBounds (cx - 60, y, 120, 16);
    k.s.setBounds (cx - d / 2 - 6, y + 16, d + 12, d + 12);
    k.value.setBounds (cx - 60, y + 18 + d + 10, 120, 15);
}

void PaysageEditor::paint (juce::Graphics& g)
{
    g.fillAll (kBlack);
    g.setColour (kWhite);
    g.setFont (PAYS_FONT_B (22.0f));
    g.drawText ("PAYSAGE", 20, 10, 200, 28, juce::Justification::left);
    g.setColour (kGrey);
    g.setFont (PAYS_FONT (12.0f));
    for (auto& [x, t] : std::vector<std::pair<int, const char*>> { { 20, "FILTRES" }, { 402, "STEREO" }, { 610, "HARMONIQUES" }, { 885, "TRANSITOIRE" } })
        g.drawText (t, x, 640, 200, 14, juce::Justification::left);
    g.setColour (kDark);
    g.drawHorizontalLine (632, 20.0f, (float) kW - 20.0f);
}

void PaysageEditor::resized()
{
    int x = kW - 20;
    auto placeChoice = [&] (const char* id, int w)
    {
        for (auto& [cid, b] : choices) if (cid == id) { x -= w; b->setBounds (x, 12, w - 8, 26); }
    };
    if (blindT) { x -= 90; blindT->b.setBounds (x, 12, 82, 26); }
    placeChoice ("quality", 160);
    placeChoice ("colour", 150);
    placeChoice ("mode", 160);
    sand.setBounds (20, 48, kW - 40, 300);

    // band strip
    const int colW = 128, top = 362;
    for (int i = 0; i < pays::kMaxBands; ++i)
    {
        const bool vis = i < shownBands;
        for (auto* k : { bandFreq[i], bandGain[i], bandBal[i] })
        {
            k->s.setVisible (vis); k->name.setVisible (vis); k->value.setVisible (vis && ! blindNow);
        }
        bandOn[i]->b.setVisible (vis);
        if (! vis) continue;
        const int cx = 30 + colW / 2 + i * colW;
        bandOn[i]->b.setBounds (cx - 18, top, 36, 22);
        placeKnob (*bandFreq[i], cx - 30, top + 26, 50);
        placeKnob (*bandGain[i], cx + 30, top + 26, 50);
        placeKnob (*bandBal[i], cx, top + 128, 52);
    }
    plus.setBounds (kW - 70, top + 40, 44, 30);
    minus.setBounds (kW - 70, top + 80, 44, 30);

    // bottom row
    const int y = 662, d = 58;
    auto k = [&] (const char* id) { return byId[id]; };
    placeKnob (*k ("lc_freq"), 60, y, d);
    placeKnob (*k ("hc_freq"), 150, y, d);
    placeKnob (*k ("contrast"), 250, y, 70);
    placeKnob (*k ("width"), 440, y, d);
    placeKnob (*k ("rot_angle"), 540, y, d);
    placeKnob (*k ("harm_freq"), 640, y, d);
    placeKnob (*k ("harm_amt"), 730, y, d);
    placeKnob (*k ("harm_decay"), 820, y, d);
    placeKnob (*k ("tr_focus"), 920, y, d);
    placeKnob (*k ("tr_time"), 1010, y, d);
    placeKnob (*k ("tr_soft"), 1100, y, d);
    placeKnob (*k ("out"), 1150, 520, 44);

    // toggles of the bottom row, in creation order: lc_on, hc_on, transfo, rot_on, harm_on, tr_on, tr_phase, blind
    const int ty = y + 112;
    auto at = [&] (int idx) -> juce::TextButton& { return toggles[(size_t) (pays::kMaxBands + idx)]->b; };
    at (0).setBounds (36, ty, 48, 22);
    at (1).setBounds (126, ty, 48, 22);
    at (2).setBounds (215, ty, 70, 22);
    at (3).setBounds (516, ty, 48, 22);
    at (4).setBounds (706, ty, 48, 22);
    at (5).setBounds (896, ty, 48, 22);
    at (6).setBounds (986, ty, 60, 22);
    soloM.setBounds (400, ty, 70, 22);
    soloS.setBounds (400, ty + 28, 70, 22);
    for (auto& [cid, b] : choices) if (cid == "rot_mode") b->setBounds (500, ty + 28, 80, 22);
}
