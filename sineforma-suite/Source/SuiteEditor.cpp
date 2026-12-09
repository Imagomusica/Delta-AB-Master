#include "SuiteEditor.h"

SuiteEditor::SuiteEditor (SuiteProcessor& p)
    : AudioProcessorEditor (p), proc (p),
      fileMode (p.wrapperType == juce::AudioProcessor::wrapperType_Standalone)
{
    setLookAndFeel (&look);
    for (int m = 0; m < 3; ++m)
    {
        auto& t = tabs[(size_t) m];
        t.setButtonText (SuiteProcessor::moduleName (m));
        t.setClickingTogglesState (false);
        t.onClick = [this, m] { showModule (m); };
        addAndMakeVisible (t);

        levers[(size_t) m] = std::make_unique<sf::Lever> (juce::String ("Bypass ") + SuiteProcessor::moduleName (m));
        levers[(size_t) m]->setTooltip (juce::String::fromUTF8 ("ON : en service. OFF : bypass (latence conservée)"));
        addAndMakeVisible (*levers[(size_t) m]);
        leverAtt[(size_t) m] = std::make_unique<juce::ButtonParameterAttachment> (proc.bypassParam (m), *levers[(size_t) m]);
    }
    orderBox.addItemList (SuiteProcessor::orderNames(), 1);
    addAndMakeVisible (orderBox);
    orderAtt = std::make_unique<juce::ComboBoxParameterAttachment> (proc.orderParam(), orderBox);
    presetButton.onClick = [this] { showPresetMenu(); };
    presetButton.setTooltip ("Sauver / ouvrir un travail, presets par module. Sauvegarde auto chaque minute dans Documents/SineForma/Travail");
    addAndMakeVisible (presetButton);

    if (fileMode)
    {
        openButton.onClick = [this]
        {
            chooser = std::make_unique<juce::FileChooser> ("Fichier a traiter", proc.player.file().existsAsFile() ? proc.player.file() : juce::File::getSpecialLocation (juce::File::userDesktopDirectory),
                                                           proc.player.formats.getWildcardForAllFormats());
            chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                                  [this] (const juce::FileChooser& fc) { if (fc.getResult().existsAsFile()) loadFile (fc.getResult()); });
        };
        playButton.onClick = [this] { proc.player.setPlaying (! proc.player.isPlaying()); };
        linkButton.onClick = [this] { askLink(); };
        linkButton.setButtonText ("YOUTUBE");
        search.onPick = [this] (const juce::String& u, const juce::String&) { loadLink (u); proc.player.setPlaying (true); search.setVisible (false); };
        search.onClose = [this] { search.setVisible (false); grabKeyboardFocus(); };
        addChildComponent (search);
        linkButton.setTooltip ("Recherche YouTube ou lien (Cmd+F). Aussi : glisser un lien sur la fenetre, ou Cmd+V");
        aButton.onClick = [this] { setMonitor (0); };
        bButton.onClick = [this] { setMonitor (1); };
        xButton.onClick = [this] { setMonitor (2); };
        xaButton.onClick = [this] { answerX (true); };
        xbButton.onClick = [this] { answerX (false); };
        matchButton.setClickingTogglesState (true);
        matchButton.setToggleState (proc.levelMatch.load(), juce::dontSendNotification);
        matchButton.onClick = [this] { proc.levelMatch = matchButton.getToggleState(); };
        aButton.setTooltip ("Touche A. Tab : bascule A / B");
        bButton.setTooltip ("Touche B. Tab : bascule A / B");
        xButton.setTooltip ("Touche X : A ou B au hasard, a deviner");
        for (juce::Component* c : { (juce::Component*) &linkButton, (juce::Component*) &aButton, (juce::Component*) &bButton, (juce::Component*) &xButton,
                                    (juce::Component*) &xaButton, (juce::Component*) &xbButton, (juce::Component*) &matchButton })
            addAndMakeVisible (c);
        proc.abEnabled = true;
        proc.player.onChange = [safe = juce::Component::SafePointer<SuiteEditor> (this)] { if (safe != nullptr) safe->repaint(); };
        exportButton.onClick = [this] { exportFile(); };
        bitsBox.addItem ("WAV 32 BITS FLOAT", 32);
        bitsBox.addItem ("WAV 24 BITS", 24);
        bitsBox.setSelectedId (32, juce::dontSendNotification);
        for (auto* b : { &aButton, &bButton, &xButton }) b->setClickingTogglesState (false);
        for (juce::Component* c : { (juce::Component*) &openButton, (juce::Component*) &playButton, (juce::Component*) &exportButton, (juce::Component*) &bitsBox })
            addAndMakeVisible (c);
        playButton.setTooltip ("Barre d'espace");
        setWantsKeyboardFocus (true);
    }

    setSize (1240, 790 + topH());
    showModule (proc.editorTab);
    startTimerHz (30);
}

void SuiteEditor::dropModuleEditor()
{
    if (modEditor == nullptr) return;
    modEditor->removeComponentListener (this);
    removeChildComponent (modEditor.get());
    // the module keeps a raw pointer to its editor: tell it before deleting, or the next tab shows a dead editor (blank)
    if (shown >= 0) proc.module (shown).editorBeingDeleted (modEditor.get());
    modEditor.reset();
}

SuiteEditor::~SuiteEditor()
{
    dropModuleEditor();
    setLookAndFeel (nullptr);
}

void SuiteEditor::showModule (int m)
{
    if (m == shown && modEditor != nullptr) return;
    dropModuleEditor();
    shown = m;
    proc.editorTab = m;
    modEditor.reset (proc.module (m).createEditorIfNeeded());
    if (modEditor != nullptr)
    {
        addAndMakeVisible (*modEditor);
        modEditor->addComponentListener (this);
    }
    for (int i = 0; i < 3; ++i) tabs[(size_t) i].setToggleState (i == m, juce::dontSendNotification);
    fitToModule();
    repaint();
}

void SuiteEditor::fitToModule()
{
    const int w = juce::jmax (1240, modEditor != nullptr ? modEditor->getWidth() : 1000);
    const int h = topH() + (modEditor != nullptr ? modEditor->getHeight() : 600);
    if (w != getWidth() || h != getHeight()) setSize (w, h);
    else resized();
}

void SuiteEditor::componentMovedOrResized (juce::Component& c, bool, bool wasResized)
{
    if (wasResized && &c == modEditor.get()) fitToModule();
}

void SuiteEditor::layoutChain()
{
    const auto o = proc.currentOrder();
    lastOrder = o;
    auto r = chainArea;
    const int slot = r.getWidth() / 3;
    for (int k = 0; k < 3; ++k)
    {
        const int m = o[(size_t) k];
        auto s = r.removeFromLeft (slot).reduced (k == 0 ? 0 : 14, 0).withTrimmedRight (k == 2 ? 0 : 14);
        levers[(size_t) m]->setBounds (s.removeFromRight (54));
        s.removeFromRight (6);
        tabs[(size_t) m].setBounds (s);
    }
}

void SuiteEditor::resized()
{
    auto bar = getLocalBounds().removeFromTop (kBarH).reduced (16, 0);
    bar.removeFromLeft (190);                         // SINEFORMA mark
    meterArea = bar.removeFromRight (250).reduced (0, 7);
    bar.removeFromRight (16);
    latArea = bar.removeFromRight (120);
    bar.removeFromRight (16);
    auto top = bar.withTrimmedTop (14).withHeight (34);
    chainArea = top;
    orderBox.setBounds (bar.withTop (top.getBottom() + 8).withHeight (22).withWidth (juce::jmin (330, bar.getWidth())));
    presetButton.setBounds (orderBox.getBounds().withX (orderBox.getRight() + 10).withWidth (110));
    layoutChain();
    if (fileMode)
    {
        auto all = getLocalBounds().withTop (kBarH).withHeight (kFileH).reduced (16, 0);
        auto f = all.removeFromTop (46).reduced (0, 8);
        fileArea = f;
        openButton.setBounds (f.removeFromLeft (84));
        f.removeFromLeft (6);
        linkButton.setBounds (f.removeFromLeft (92));
        f.removeFromLeft (6);
        playButton.setBounds (f.removeFromLeft (90));
        auto g2 = all.reduced (0, 6).withTrimmedBottom (2);
        aButton.setBounds (g2.removeFromLeft (150)); g2.removeFromLeft (6);
        bButton.setBounds (g2.removeFromLeft (150)); g2.removeFromLeft (14);
        xButton.setBounds (g2.removeFromLeft (60)); g2.removeFromLeft (6);
        xaButton.setBounds (g2.removeFromLeft (70)); g2.removeFromLeft (6);
        xbButton.setBounds (g2.removeFromLeft (70)); g2.removeFromLeft (14);
        matchButton.setBounds (g2.removeFromRight (130));
        g2.removeFromRight (12);
        abInfoArea = g2;
        exportButton.setBounds (f.removeFromRight (110));
        f.removeFromRight (8);
        bitsBox.setBounds (f.removeFromRight (170).reduced (0, 3));
        f.removeFromRight (16);
        f.removeFromLeft (16);
        posArea = f;
    }
    if (modEditor != nullptr) modEditor->setTopLeftPosition (0, topH());
    if (search.isVisible()) search.setBounds (getLocalBounds().withTop (topH()).reduced (40, 30));
}

void SuiteEditor::paint (juce::Graphics& g)
{
    const ScopedFpMask fpMask;
    g.fillAll (sf::paper);
    auto bar = getLocalBounds().removeFromTop (kBarH);
    g.setColour (sf::ink);
    g.fillRect (bar.removeFromBottom (4));

    g.setFont (sf::font (26.0f, true));
    g.drawText ("SINEFORMA", 16, 12, 190, 30, juce::Justification::left);
    g.setFont (sf::font (12.0f, true));
    g.drawText ("MASTERING", 18, 44, 190, 16, juce::Justification::left);

    // arrows of the chain
    const auto o = proc.currentOrder();
    for (int k = 0; k < 2; ++k)
    {
        const auto a = levers[(size_t) o[(size_t) k]]->getBounds();
        const auto b = tabs[(size_t) o[(size_t) k + 1]].getBounds();
        const float y = (float) a.getCentreY(), x0 = (float) a.getRight() + 3.0f, x1 = (float) b.getX() - 3.0f;
        g.drawLine (x0, y, x1 - 6.0f, y, 2.0f);
        juce::Path p; p.addTriangle (x1 - 8.0f, y - 5.0f, x1 - 8.0f, y + 5.0f, x1, y);
        g.fillPath (p);
    }

    // latency
    const int lat = proc.totalLatency();
    const double fs = juce::jmax (1.0, proc.getSampleRate());
    g.setFont (sf::font (11.0f, true));
    g.drawText ("LATENCE", latArea.withHeight (16).translated (0, 16), juce::Justification::left);
    g.setFont (sf::font (18.0f, true));
    g.drawText (juce::String (lat * 1000.0 / fs, lat * 1000.0 / fs < 100.0 ? 1 : 0) + " ms", latArea.withTrimmedTop (32).withHeight (22), juce::Justification::left);
    g.setFont (sf::font (11.0f));
    g.drawText (juce::String (lat) + " ech.", latArea.withTrimmedTop (54).withHeight (14), juce::Justification::left);

    // Nagra modulometers: IN and OUT, two needles each (L full, R hollow tip), peak dBFS, -40..+3
    auto m = meterArea;
    const int faceW = (m.getWidth() - 10) / 2;
    drawModulometer (g, m.removeFromLeft (faceW), "IN", inDb[0], inDb[1]);
    m.removeFromLeft (10);
    drawModulometer (g, m.removeFromLeft (faceW), "OUT", outDb[0], outDb[1]);

    if (fileMode) paintFileStrip (g);
}

static float modPos (float db)   // Nagra-like scale: 0 dB at 82 %, the bottom 20 dB squeezed
{
    db = juce::jlimit (-40.0f, 3.0f, db);
    return db >= -20.0f ? 0.30f + 0.52f * (db + 20.0f) / 20.0f + (db > 0.0f ? 0.0f : 0.0f) : 0.30f * (db + 40.0f) / 20.0f;
}

void SuiteEditor::drawModulometer (juce::Graphics& g, juce::Rectangle<int> r, const char* label, float dbL, float dbR)
{
    const auto f = r.toFloat();
    g.setColour (sf::paper); g.fillRect (f);
    g.setColour (sf::ink); g.drawRect (f, 2.0f);
    const float a0 = -0.72f, a1 = 0.72f;                       // radians either side of vertical
    const juce::Point<float> piv (f.getCentreX(), f.getBottom() + f.getHeight() * 0.30f);
    const float rad = f.getHeight() * 0.92f;
    auto at = [&] (float p, float rr) { const float a = a0 + (a1 - a0) * p; return piv + juce::Point<float> (std::sin (a) * rr, -std::cos (a) * rr); };

    // scale arc, thick above 0 dB
    juce::Path arc; arc.addCentredArc (piv.x, piv.y, rad, rad, 0.0f, a0, a0 + (a1 - a0) * modPos (0.0f), true);
    g.strokePath (arc, juce::PathStrokeType (1.2f));
    juce::Path red; red.addCentredArc (piv.x, piv.y, rad, rad, 0.0f, a0 + (a1 - a0) * modPos (0.0f), a1, true);
    g.strokePath (red, juce::PathStrokeType (4.0f));
    g.setFont (sf::font (8.5f, true));
    for (float db : { -40.0f, -30.0f, -20.0f, -15.0f, -10.0f, -6.0f, -3.0f, 0.0f, 3.0f })
    {
        const bool major = db == -40.0f || db == -20.0f || db == -10.0f || db == 0.0f || db == 3.0f;
        const float p = modPos (db);
        g.drawLine (juce::Line<float> (at (p, rad), at (p, rad + (major ? 6.0f : 3.5f))), major ? 1.5f : 1.0f);
        if (major)
        {
            const auto t = at (p, rad + 12.0f);
            g.drawText (db > 0 ? "+" + juce::String ((int) db) : juce::String ((int) db), juce::Rectangle<float> (24, 10).withCentre (t), juce::Justification::centred);
        }
    }
    g.setFont (sf::font (9.0f, true));
    g.drawText (label, f.reduced (5, 3).withTrimmedTop (f.getHeight() - 16), juce::Justification::bottomLeft);
    g.setFont (sf::font (8.0f));
    g.drawText ("dB", f.reduced (5, 3).withTrimmedTop (f.getHeight() - 16), juce::Justification::bottomRight);

    // needles (clipped to the face)
    juce::Graphics::ScopedSaveState ss (g);
    g.reduceClipRegion (r.reduced (2));
    for (int c = 1; c >= 0; --c)
    {
        const float p = modPos (c == 0 ? dbL : dbR);
        const auto tip = at (p, rad + 4.0f);
        g.drawLine (juce::Line<float> (piv, tip), c == 0 ? 2.0f : 1.0f);
        if (c == 1) g.drawEllipse (juce::Rectangle<float> (5, 5).withCentre (at (p, rad - 6.0f)), 1.0f);
    }
    // peak lamp
    if (juce::jmax (dbL, dbR) > -0.1f) g.fillRect (juce::Rectangle<float> (7, 7).withPosition (f.getRight() - 11.0f, f.getY() + 4.0f));
    else g.drawRect (juce::Rectangle<float> (7, 7).withPosition (f.getRight() - 11.0f, f.getY() + 4.0f), 1.0f);
}

void SuiteEditor::paintFileStrip (juce::Graphics& g)
{
    auto strip = getLocalBounds().withTop (kBarH).withHeight (kFileH);
    g.setColour (sf::paper); g.fillRect (strip);
    g.setColour (sf::ink); g.fillRect (strip.removeFromBottom (2));
    g.fillRect (strip.withTop (strip.getY() + 46).withHeight (1).reduced (16, 0));

    // A/B line: loudness of both, level offset, ABX score
    {
        g.setFont (sf::font (11.0f, true));
        const float lo = proc.loudOrig.load(), lp = proc.loudProc.load();
        auto r2 = abInfoArea;
        auto l1 = r2.removeFromTop (r2.getHeight() / 2);
        juce::String t1 = lo > -100.0f ? "ORIGINAL " + juce::String (lo, 1) + "   TRAITE " + juce::String (lp, 1) + " LUFS   ECART "
                                         + (lp - lo >= 0 ? "+" : "") + juce::String (lp - lo, 1) + " dB" : "A / B : ORIGINAL ET TRAITE, MEME PLACE, MEME NIVEAU";
        g.drawText (t1, l1, juce::Justification::centredLeft);
        g.setFont (sf::font (11.0f));
        juce::String t2 = abxTrials > 0 ? "ABX " + juce::String (abxRight) + " / " + juce::String (abxTrials) + "   p = " + juce::String (abxP(), 3)
                                          + (abxLast.isNotEmpty() ? "   (" + abxLast + ")" : juce::String())
                                        : juce::String ("X : A ou B au hasard, puis X = A ou X = B");
        g.drawText (t2, r2, juce::Justification::centredLeft);
    }

    auto& pl = proc.player;
    auto r = posArea;
    auto info = r.removeFromTop (13);
    g.setFont (sf::font (11.0f, true));
    if (! pl.isLoaded())
    {
        const auto st = pl.status();
        g.drawText (st.isNotEmpty() ? st.toUpperCase() : rendering ? juce::String ("EXPORT EN COURS")
                                    : juce::String ("GLISSER UN FICHIER AUDIO OU UN LIEN ICI (OU CMD+V)"), posArea, juce::Justification::centredLeft);
        return;
    }
    if (pl.isStreaming())
    {
        const auto st = pl.status();
        g.drawText (pl.title().toUpperCase(), info.withTrimmedRight (240), juce::Justification::left);
        g.setFont (sf::font (11.0f));
        const double p = pl.position();
        g.drawText ((st.isNotEmpty() ? st.toUpperCase() + "   " : juce::String()) + "LIEN " + juce::String ((int) (p / 60)) + ":" + juce::String (std::fmod (p, 60.0), 1).paddedLeft ('0', 4)
                    + "   +" + juce::String (pl.bufferedSeconds(), 0) + " s en avance", info, juce::Justification::right);
        auto bar = r.withTrimmedTop (3);
        g.drawRect (bar, 1);
        g.fillRect (bar.withWidth (juce::roundToInt (bar.getWidth() * juce::jlimit (0.0, 1.0, pl.bufferedSeconds() / 40.0))).reduced (0, bar.getHeight() / 3));
        return;
    }
    auto t = [] (double s) { const int m = (int) (s / 60.0); return juce::String (m) + ":" + juce::String (s - 60.0 * m, 1).paddedLeft ('0', 4); };
    const double len = juce::jmax (0.001, pl.length()), pos = juce::jlimit (0.0, len, pl.position());
    g.drawText (pl.title().toUpperCase(), info.withTrimmedRight (200), juce::Justification::left);
    g.setFont (sf::font (11.0f));
    g.drawText (t (pos) + " / " + t (len) + "   " + juce::String (pl.fileRate() / 1000.0, 1) + " kHz " + juce::String (pl.fileBits()) + " b",
                info, juce::Justification::right);
    auto bar = r.withTrimmedTop (3);
    g.drawRect (bar, 1);
    g.fillRect (bar.withWidth (juce::roundToInt (bar.getWidth() * pos / len)));
    if (rendering) { g.setColour (sf::paper); g.drawText ("EXPORT EN COURS", bar, juce::Justification::centred); g.setColour (sf::ink); }
}

bool SuiteEditor::isInterestedInFileDrag (const juce::StringArray& files)
{
    if (! fileMode) return false;
    for (auto& f : files)
        if (proc.player.formats.findFormatForFileExtension (juce::File (f).getFileExtension()) != nullptr || juce::File (f).hasFileExtension ("webloc;url")) return true;
    return false;
}

void SuiteEditor::filesDropped (const juce::StringArray& files, int, int)
{
    dragOver = false;
    for (auto& f : files)
        if (juce::File (f).hasFileExtension ("webloc;url"))
        {
            auto u = juce::File (f).hasFileExtension ("webloc") ? FilePlayer::urlFromWebloc (juce::File (f))
                                                                 : juce::File (f).loadFileAsString().fromFirstOccurrenceOf ("URL=", false, false).upToFirstOccurrenceOf ("\n", false, false).trim();
            if (u.isNotEmpty()) { loadLink (u); return; }
        }
    for (auto& f : files)
        if (proc.player.formats.findFormatForFileExtension (juce::File (f).getFileExtension()) != nullptr) { loadFile (juce::File (f)); break; }
    repaint();
}

void SuiteEditor::loadFile (const juce::File& f)
{
    juce::String err;
    if (! proc.player.load (f, err))
        juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::WarningIcon, "SineForma Mastering", err);
    proc.resetLoudness();
    repaint();
}

void SuiteEditor::loadLink (const juce::String& u)
{
    if (! FilePlayer::looksLikeUrl (u)) return;
    proc.player.loadUrl (u);
    proc.resetLoudness();
    repaint();
}

void SuiteEditor::askLink()
{
    search.setBounds (getLocalBounds().withTop (topH()).reduced (40, 30));
    search.toFront (true);
    search.open();
}

void SuiteEditor::setMonitor (int m)
{
    if (m == 2)
    {
        if (! xDrawn) { xIsOriginal = rng.nextBool(); xDrawn = true; }
        proc.monitor = xIsOriginal ? 0 : 1;
    }
    else proc.monitor = m;
    listening = m;
    aButton.setToggleState (m == 0, juce::dontSendNotification);
    bButton.setToggleState (m == 1, juce::dontSendNotification);
    xButton.setToggleState (m == 2, juce::dontSendNotification);
    repaint();
}

void SuiteEditor::answerX (bool saysOriginal)
{
    if (! xDrawn) { setMonitor (2); return; }
    ++abxTrials;
    const bool right = saysOriginal == xIsOriginal;
    if (right) ++abxRight;
    abxLast = juce::String (right ? "juste" : "faux") + " : X etait " + (xIsOriginal ? "A" : "B");
    xDrawn = false;
    if (listening == 2) setMonitor (2);   // a new X at once
    repaint();
}

double SuiteEditor::abxP() const   // one-sided binomial, chance = 1/2
{
    double p = 0.0;
    for (int k = abxRight; k <= abxTrials; ++k)
    {
        double c = 1.0;
        for (int i = 0; i < k; ++i) c = c * (abxTrials - i) / (i + 1);
        p += c * std::pow (0.5, abxTrials);
    }
    return p;
}

void SuiteEditor::mouseDown (const juce::MouseEvent& e)
{
    if (fileMode && proc.player.isLoaded() && posArea.contains (e.getPosition()))
        proc.player.setPosition (proc.player.length() * juce::jlimit (0.0, 1.0, (e.x - posArea.getX()) / (double) juce::jmax (1, posArea.getWidth())));
}

void SuiteEditor::mouseDrag (const juce::MouseEvent& e) { mouseDown (e); }

bool SuiteEditor::keyPressed (const juce::KeyPress& k)
{
    if (! fileMode) return false;
    if (k == juce::KeyPress::spaceKey && proc.player.isLoaded()) { proc.player.setPlaying (! proc.player.isPlaying()); return true; }
    if (k == juce::KeyPress ('f', juce::ModifierKeys::commandModifier, 0)) { askLink(); return true; }
    if (k == juce::KeyPress ('v', juce::ModifierKeys::commandModifier, 0)) { loadLink (juce::SystemClipboard::getTextFromClipboard().trim()); return true; }
    if (k == juce::KeyPress::tabKey) { setMonitor (listening == 0 ? 1 : 0); return true; }
    const auto c = juce::CharacterFunctions::toLowerCase (k.getTextCharacter());
    if (! k.getModifiers().isAnyModifierKeyDown())
    {
        if (c == 'a') { setMonitor (0); return true; }
        if (c == 'b') { setMonitor (1); return true; }
        if (c == 'x') { setMonitor (2); return true; }
    }
    return false;
}

namespace
{
    // offline export on a copy of the suite (same settings), so the sound playing keeps going
    struct RenderJob : juce::ThreadWithProgressWindow
    {
        RenderJob (std::unique_ptr<SuiteProcessor> s, juce::File i, juce::File o, int b, std::atomic<bool>& flag)
            : ThreadWithProgressWindow ("Export SineForma", true, true), suite (std::move (s)), in (i), out (o), bits (b), busy (flag)
        { setStatusMessage (out.getFileName()); }

        void run() override
        {
            const auto t0 = juce::Time::getMillisecondCounterHiRes();
            result = SuiteProcessor::renderFile (*suite, in, out, bits, [this] (double p) { setProgress (p); return ! threadShouldExit(); });
            seconds = (juce::Time::getMillisecondCounterHiRes() - t0) / 1000.0;
        }

        void threadComplete (bool cancelled) override
        {
            busy = false;
            if (cancelled || result.getErrorMessage() == "annule") {}
            else if (result.wasOk())
            {
                out.revealToUser();
                juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::InfoIcon, "Export termine",
                    out.getFullPathName() + "\n" + juce::String (bits == 24 ? "24 bits" : "32 bits float") + ", " + juce::String (seconds, 1) + " s");
            }
            else juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::WarningIcon, "Export", result.getErrorMessage());
            delete this;
        }

        std::unique_ptr<SuiteProcessor> suite;
        juce::File in, out;
        int bits;
        std::atomic<bool>& busy;
        juce::Result result { juce::Result::ok() };
        double seconds = 0.0;
    };
}

void SuiteEditor::exportFile()
{
    auto& pl = proc.player;
    if (! pl.isLoaded()) { openButton.triggerClick(); return; }
    if (pl.isStreaming())
    {
        juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::InfoIcon, "Export", "Le lien arrive encore : l'export sera possible quand il sera complet (un direct ne finit jamais).");
        return;
    }
    if (rendering) return;
    const juce::File in = pl.file();
    const int bits = bitsBox.getSelectedId() == 24 ? 24 : 32;
    const bool fromLink = in.getParentDirectory().getFileName() == "liens";
    const juce::File suggested = fromLink ? juce::File::getSpecialLocation (juce::File::userDesktopDirectory)
                                                .getChildFile (juce::File::createLegalFileName (pl.title()).substring (0, 80) + " - SineForma.wav")
                                          : in.getSiblingFile (in.getFileNameWithoutExtension() + " - SineForma.wav");
    chooser = std::make_unique<juce::FileChooser> ("Exporter le fichier traite", suggested, "*.wav");
    chooser->launchAsync (juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles | juce::FileBrowserComponent::warnAboutOverwriting,
        [this, in, bits] (const juce::FileChooser& fc)
        {
            auto out = fc.getResult();
            if (out == juce::File()) return;
            out = out.withFileExtension ("wav");
            if (out == in) { juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::WarningIcon, "Export", "Choisir un autre nom que le fichier source."); return; }

            // a copy of the suite with the current settings, prepared offline at the file's rate
            juce::MemoryBlock st; proc.getStateInformation (st);
            auto copy = std::make_unique<SuiteProcessor>();
            copy->setStateInformation (st.getData(), (int) st.getSize());
            const double fsFile = proc.player.fileRate();
            copy->setPlayConfigDetails (2, 2, fsFile, 512);
            copy->setNonRealtime (true);
            copy->prepareToPlay (fsFile, 512);
            rendering = true;
            repaint();
            auto* job = new RenderJob (std::move (copy), in, out, bits, rendering);
            juce::Timer::callAfterDelay (800, [job] { job->launchThread(); });   // lets the modules' async set-up run first
        });
}

void SuiteEditor::timerCallback()
{
    auto decay = [] (float& db, std::atomic<float>& peak)
    {
        const float v = peak.exchange (0.0f);
        const float vdb = juce::Decibels::gainToDecibels (v, -120.0f);
        db = vdb > db ? db + 0.6f * (vdb - db) : juce::jmax (vdb, db - 0.8f);   // quick rise, ~24 dB/s fall, like a Nagra needle
    };
    for (int c = 0; c < 2; ++c) { decay (inDb[c], proc.inPeak[c]); decay (outDb[c], proc.outPeak[c]); }
    if (proc.currentOrder() != lastOrder) layoutChain();
    if (++autosaveTicks >= 30 * 60) { autosaveTicks = 0; autosave(); }
    if (fileMode)
    {
        playButton.setButtonText (proc.player.isPlaying() ? "STOP" : "LECTURE");
        repaint (0, kBarH, getWidth(), kFileH);
    }
    repaint (0, 0, getWidth(), topH());
}

ScaledSuiteEditor::ScaledSuiteEditor (SuiteProcessor& p)
    : AudioProcessorEditor (p), proc (p), content (p)
{
    // the size saved by the last editor, read BEFORE setResizeLimits: the limits resize this (still 0 x 0) editor to
    // the minimum, and resized() would overwrite the saved size with 560 x 400
    int w = proc.editorW, h = proc.editorH;
    addAndMakeVisible (content);
    content.addComponentListener (this);
    setResizable (true, true);
    setResizeLimits (560, 400, 4000, 3000);

    if (w <= 0 || h <= 0)   // first opening: the natural size, shrunk to fit the screen if needed
    {
        auto area = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay() != nullptr
                      ? juce::Desktop::getInstance().getDisplays().getPrimaryDisplay()->userArea : juce::Rectangle<int> (0, 0, 1440, 860);
        if (area.getWidth() < 800 || area.getHeight() < 500) area = juce::Rectangle<int> (0, 0, 1440, 860);   // no usable screen info (headless host)
        const double s = juce::jmin (1.0, (area.getWidth() - 40) / (double) content.getWidth(), (area.getHeight() - 70) / (double) content.getHeight());
        w = juce::roundToInt (content.getWidth() * s); h = juce::roundToInt (content.getHeight() * s);
    }
    setSize (w, h);
}

ScaledSuiteEditor::~ScaledSuiteEditor()
{
    content.removeComponentListener (this);
}

void ScaledSuiteEditor::resized()
{
    const int cw = juce::jmax (1, content.getWidth()), ch = juce::jmax (1, content.getHeight());
    const float s = juce::jmin (getWidth() / (float) cw, getHeight() / (float) ch);
    const float x = 0.5f * ((float) getWidth() - s * (float) cw), y = 0.5f * ((float) getHeight() - s * (float) ch);
    content.setTransform (juce::AffineTransform::scale (s).translated (x, y));
    proc.editorW = getWidth(); proc.editorH = getHeight();
}

namespace
{
    juce::File sfDir (const juce::String& sub)
    {
        auto root = juce::File::getSpecialLocation (juce::File::userDocumentsDirectory).getChildFile ("SineForma");
        auto d = root.getChildFile (sub);
        // Delta Comp is now MEGALITH: its presets folder moves with it (once)
        if (sub == "Presets/MEGALITH" && ! d.exists() && root.getChildFile ("Presets/DELTA COMP").isDirectory())
            root.getChildFile ("Presets/DELTA COMP").moveFileTo (d);
        d.createDirectory();
        return d;
    }
    const char* kModDir[] = { "DUNE", "MEGALITH", "PAYSAGE" };
}

void SuiteEditor::autosave()
{
    juce::MemoryBlock st; proc.getStateInformation (st);
    if (st == lastAutosave) return;
    lastAutosave = st;
    auto dir = sfDir ("Travail");
    auto f = dir.getChildFile ("autosave.sineforma");
    if (f.existsAsFile()) f.copyFileTo (dir.getChildFile ("autosave-precedent.sineforma"));
    f.replaceWithData (st.getData(), st.getSize());
}

void SuiteEditor::showPresetMenu()
{
    const int m = juce::jlimit (0, 2, shown);
    juce::PopupMenu menu, load;
    menu.addSectionHeader ("TRAVAIL (TOUTE LA SUITE)");
    menu.addItem (1, "Sauver le travail...");
    menu.addItem (2, "Ouvrir un travail...");
    menu.addItem (3, "Revenir a la sauvegarde auto (" + sfDir ("Travail").getChildFile ("autosave.sineforma").getLastModificationTime().toString (false, true, false) + ")",
                  sfDir ("Travail").getChildFile ("autosave.sineforma").existsAsFile());
    menu.addSectionHeader (juce::String ("PRESETS ") + kModDir[m]);
    menu.addItem (10, juce::String ("Sauver un preset ") + kModDir[m] + "...");
    auto files = sfDir (juce::String ("Presets/") + kModDir[m]).findChildFiles (juce::File::findFiles, false, "*.preset");
    std::sort (files.begin(), files.end(), [] (const juce::File& a, const juce::File& b) { return a.getFileName().compareNatural (b.getFileName()) < 0; });
    for (int i = 0; i < files.size(); ++i) load.addItem (100 + i, files[i].getFileNameWithoutExtension());
    menu.addSubMenu (juce::String ("Charger un preset ") + kModDir[m], load, ! files.isEmpty());
    menu.addItem (11, "Ouvrir le dossier des presets");

    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&presetButton), [this, m, files] (int r)
    {
        auto setFrom = [this] (const juce::File& f)
        {
            juce::MemoryBlock mb;
            if (! f.loadFileAsData (mb) || mb.getSize() == 0) return;
            const int keep = shown;
            dropModuleEditor();        // the module editors follow the new state when re-created
            proc.setStateInformation (mb.getData(), (int) mb.getSize());
            shown = -1; showModule (keep);
        };
        if (r == 1)
        {
            chooser = std::make_unique<juce::FileChooser> ("Sauver le travail", sfDir ("Travail").getChildFile ("travail.sineforma"), "*.sineforma");
            chooser->launchAsync (juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::warnAboutOverwriting, [this] (const juce::FileChooser& fc)
            {
                auto f = fc.getResult(); if (f == juce::File()) return;
                juce::MemoryBlock st; proc.getStateInformation (st);
                f.withFileExtension ("sineforma").replaceWithData (st.getData(), st.getSize());
            });
        }
        else if (r == 2)
        {
            chooser = std::make_unique<juce::FileChooser> ("Ouvrir un travail", sfDir ("Travail"), "*.sineforma");
            chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                                  [setFrom] (const juce::FileChooser& fc) { if (fc.getResult().existsAsFile()) setFrom (fc.getResult()); });
        }
        else if (r == 3) setFrom (sfDir ("Travail").getChildFile ("autosave.sineforma"));
        else if (r == 10)
        {
            auto* w = new juce::AlertWindow (juce::String ("Preset ") + kModDir[m], "Nom du preset", juce::MessageBoxIconType::NoIcon, this);
            w->addTextEditor ("name", {}, "Nom");
            w->addButton ("SAUVER", 1, juce::KeyPress (juce::KeyPress::returnKey));
            w->addButton ("ANNULER", 0, juce::KeyPress (juce::KeyPress::escapeKey));
            w->enterModalState (true, juce::ModalCallbackFunction::create ([this, w, m] (int res)
            {
                const auto name = juce::File::createLegalFileName (w->getTextEditorContents ("name").trim());
                if (res != 1 || name.isEmpty()) return;
                juce::MemoryBlock st; proc.module (m).getStateInformation (st);
                sfDir (juce::String ("Presets/") + kModDir[m]).getChildFile (name + ".preset").replaceWithData (st.getData(), st.getSize());
            }), true);
        }
        else if (r == 11) sfDir (juce::String ("Presets/") + kModDir[m]).startAsProcess();
        else if (r >= 100 && r - 100 < files.size())
        {
            juce::MemoryBlock mb;
            if (files[r - 100].loadFileAsData (mb) && mb.getSize() > 0)
            {
                const int keep = shown;
                dropModuleEditor();
                proc.module (m).setStateInformation (mb.getData(), (int) mb.getSize());
                shown = -1; showModule (keep);
            }
        }
    });
}
