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
        exportButton.onClick = [this] { exportFile(); };
        bitsBox.addItem ("WAV 32 BITS FLOAT", 32);
        bitsBox.addItem ("WAV 24 BITS", 24);
        bitsBox.setSelectedId (32, juce::dontSendNotification);
        for (juce::Component* c : { (juce::Component*) &openButton, (juce::Component*) &playButton, (juce::Component*) &exportButton, (juce::Component*) &bitsBox })
            addAndMakeVisible (c);
        playButton.setTooltip ("Barre d'espace");
        setWantsKeyboardFocus (true);
    }

    setSize (1240, 790 + topH());
    showModule (SuiteProcessor::Dune);
    startTimerHz (30);
}

SuiteEditor::~SuiteEditor()
{
    if (modEditor != nullptr) modEditor->removeComponentListener (this);
    modEditor.reset();
    setLookAndFeel (nullptr);
}

void SuiteEditor::showModule (int m)
{
    if (m == shown && modEditor != nullptr) return;
    if (modEditor != nullptr) { modEditor->removeComponentListener (this); removeChildComponent (modEditor.get()); }
    modEditor.reset();
    shown = m;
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
    const int w = juce::jmax (1000, modEditor != nullptr ? modEditor->getWidth() : 1000);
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
    meterArea = bar.removeFromRight (120).reduced (0, 18);
    bar.removeFromRight (16);
    latArea = bar.removeFromRight (150);
    bar.removeFromRight (16);
    auto top = bar.withTrimmedTop (14).withHeight (34);
    chainArea = top;
    orderBox.setBounds (bar.withTop (top.getBottom() + 8).withHeight (22).withWidth (juce::jmin (330, bar.getWidth())));
    layoutChain();
    if (fileMode)
    {
        auto f = getLocalBounds().withTop (kBarH).withHeight (kFileH).reduced (16, 8);
        fileArea = f;
        openButton.setBounds (f.removeFromLeft (90));
        f.removeFromLeft (8);
        playButton.setBounds (f.removeFromLeft (90));
        exportButton.setBounds (f.removeFromRight (110));
        f.removeFromRight (8);
        bitsBox.setBounds (f.removeFromRight (170).reduced (0, 3));
        f.removeFromRight (16);
        f.removeFromLeft (16);
        posArea = f;
    }
    if (modEditor != nullptr) modEditor->setTopLeftPosition (0, topH());
}

void SuiteEditor::paint (juce::Graphics& g)
{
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

    // meters: IN L R, OUT L R, -60..0 dBFS, solid black bars
    auto m = meterArea;
    const int colW = m.getWidth() / 4;
    const float vals[4] = { inDb[0], inDb[1], outDb[0], outDb[1] };
    for (int i = 0; i < 4; ++i)
    {
        auto col = m.removeFromLeft (colW).reduced (i % 2 == 0 ? 2 : 1, 0).withTrimmedRight (i % 2 == 0 ? 0 : 8);
        g.drawRect (col, 1);
        const float f = juce::jlimit (0.0f, 1.0f, (vals[i] + 60.0f) / 60.0f);
        g.fillRect (col.withTop (col.getBottom() - juce::roundToInt (f * (float) col.getHeight())));
        if (vals[i] > -0.1f) { g.setColour (sf::paper); g.fillRect (col.withHeight (3)); g.setColour (sf::ink); }
    }
    g.setFont (sf::font (9.0f, true));
    g.drawText ("IN", meterArea.getX(), meterArea.getBottom() + 2, colW * 2, 12, juce::Justification::centred);
    g.drawText ("OUT", meterArea.getX() + colW * 2, meterArea.getBottom() + 2, colW * 2, 12, juce::Justification::centred);

    if (fileMode) paintFileStrip (g);
}

void SuiteEditor::paintFileStrip (juce::Graphics& g)
{
    auto strip = getLocalBounds().withTop (kBarH).withHeight (kFileH);
    g.setColour (sf::paper); g.fillRect (strip);
    g.setColour (sf::ink); g.fillRect (strip.removeFromBottom (2));

    auto& pl = proc.player;
    auto r = posArea;
    auto info = r.removeFromTop (13);
    g.setFont (sf::font (11.0f, true));
    if (! pl.isLoaded())
    {
        g.drawText (rendering ? "EXPORT EN COURS" : "GLISSER UN FICHIER AUDIO ICI (WAV, AIFF, FLAC)", posArea, juce::Justification::centredLeft);
        return;
    }
    auto t = [] (double s) { const int m = (int) (s / 60.0); return juce::String (m) + ":" + juce::String (s - 60.0 * m, 1).paddedLeft ('0', 4); };
    const double len = juce::jmax (0.001, pl.length()), pos = juce::jlimit (0.0, len, pl.position());
    g.drawText (pl.file().getFileName().toUpperCase(), info.withTrimmedRight (200), juce::Justification::left);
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
        if (proc.player.formats.findFormatForFileExtension (juce::File (f).getFileExtension()) != nullptr) return true;
    return false;
}

void SuiteEditor::filesDropped (const juce::StringArray& files, int, int)
{
    dragOver = false;
    for (auto& f : files)
        if (proc.player.formats.findFormatForFileExtension (juce::File (f).getFileExtension()) != nullptr) { loadFile (juce::File (f)); break; }
    repaint();
}

void SuiteEditor::loadFile (const juce::File& f)
{
    juce::String err;
    if (! proc.player.load (f, err))
        juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::WarningIcon, "SineForma Mastering", err);
    repaint();
}

void SuiteEditor::mouseDown (const juce::MouseEvent& e)
{
    if (fileMode && proc.player.isLoaded() && posArea.contains (e.getPosition()))
        proc.player.setPosition (proc.player.length() * juce::jlimit (0.0, 1.0, (e.x - posArea.getX()) / (double) juce::jmax (1, posArea.getWidth())));
}

void SuiteEditor::mouseDrag (const juce::MouseEvent& e) { mouseDown (e); }

bool SuiteEditor::keyPressed (const juce::KeyPress& k)
{
    if (fileMode && k == juce::KeyPress::spaceKey && proc.player.isLoaded()) { proc.player.setPlaying (! proc.player.isPlaying()); return true; }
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
    if (rendering) return;
    const juce::File in = pl.file();
    const int bits = bitsBox.getSelectedId() == 24 ? 24 : 32;
    const juce::File suggested = in.getSiblingFile (in.getFileNameWithoutExtension() + " - SineForma.wav");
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
        db = vdb > db ? vdb : juce::jmax (vdb, db - 1.5f);   // ~45 dB/s fall
    };
    for (int c = 0; c < 2; ++c) { decay (inDb[c], proc.inPeak[c]); decay (outDb[c], proc.outPeak[c]); }
    if (proc.currentOrder() != lastOrder) layoutChain();
    if (fileMode) playButton.setButtonText (proc.player.isPlaying() ? "STOP" : "LECTURE");
    repaint (0, 0, getWidth(), topH());
}
