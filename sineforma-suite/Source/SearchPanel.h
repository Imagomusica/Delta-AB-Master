#pragma once
#include <juce_gui_basics/juce_gui_basics.h>
#include "FileDeck.h"
#include "SineFormaLook.h"

// YouTube search (yt-dlp "ytsearch") or a link typed in: a field, a list of results, a click plays it through the suite.
class SearchPanel : public juce::Component, private juce::ListBoxModel
{
public:
    std::function<void (const juce::String& url, const juce::String& title)> onPick;
    std::function<void()> onClose;

    SearchPanel()
    {
        field.setTextToShowWhenEmpty ("Mots a chercher sur YouTube, ou un lien", sf::grey);
        field.setFont (sf::font (18.0f, true));
        field.setColour (juce::TextEditor::backgroundColourId, sf::paper);
        field.setColour (juce::TextEditor::textColourId, sf::ink);
        field.setColour (juce::TextEditor::outlineColourId, sf::ink);
        field.setColour (juce::TextEditor::focusedOutlineColourId, sf::ink);
        field.setColour (juce::TextEditor::highlightColourId, sf::grey);
        field.setColour (juce::CaretComponent::caretColourId, sf::ink);
        field.setIndents (10, 9);
        field.onReturnKey = [this] { go(); };
        field.onEscapeKey = [this] { if (onClose) onClose(); };
        addAndMakeVisible (field);
        searchButton.onClick = [this] { go(); };
        closeButton.onClick = [this] { if (onClose) onClose(); };
        addAndMakeVisible (searchButton); addAndMakeVisible (closeButton);
        list.setModel (this);
        list.setRowHeight (34);
        list.setColour (juce::ListBox::backgroundColourId, sf::paper);
        list.setColour (juce::ListBox::outlineColourId, sf::ink);
        list.setOutlineThickness (2);
        addAndMakeVisible (list);
    }
    ~SearchPanel() override { alive->store (false); }

    void open()
    {
        setVisible (true);
        const auto clip = juce::SystemClipboard::getTextFromClipboard().trim();
        if (field.isEmpty() && FilePlayer::looksLikeUrl (clip)) field.setText (clip);
        field.grabKeyboardFocus();
        field.selectAll();
    }

    void paint (juce::Graphics& g) override
    {
        g.fillAll (sf::paper);
        g.setColour (sf::ink);
        g.drawRect (getLocalBounds(), 4);
        g.setFont (sf::font (22.0f, true));
        g.drawText ("YOUTUBE / LIEN", 20, 14, 400, 28, juce::Justification::left);
        g.setFont (sf::font (12.0f, true));
        g.drawText (status, statusArea, juce::Justification::left);
    }

    void resized() override
    {
        auto r = getLocalBounds().reduced (20);
        r.removeFromTop (34);
        auto row = r.removeFromTop (40);
        closeButton.setBounds (row.removeFromRight (100));
        row.removeFromRight (8);
        searchButton.setBounds (row.removeFromRight (130));
        row.removeFromRight (8);
        field.setBounds (row);
        r.removeFromTop (6);
        statusArea = r.removeFromTop (20);
        r.removeFromTop (4);
        list.setBounds (r);
    }

public:
    void searchFor (const juce::String& t) { field.setText (t); go(); }

private:
    struct Hit { juce::String url, title, info; };

    void go()
    {
        const auto t = field.getText().trim();
        if (t.isEmpty()) return;
        if (FilePlayer::looksLikeUrl (t)) { if (onPick) onPick (t, t); return; }
        const auto ytdlp = FilePlayer::ytdlp();
        if (! ytdlp.existsAsFile()) { status = "yt-dlp manque dans ~/dc-tools/bin"; repaint(); return; }
        status = "RECHERCHE : " + t.toUpperCase() + " ...";
        hits.clear(); list.updateContent(); repaint();
        const int ticket = ++searchId;
        auto flag = alive;
        juce::Thread::launch ([this, flag, ticket, t, ytdlp]
        {
            juce::ChildProcess p;
            std::vector<Hit> found;
            auto publish = [this, flag, ticket] (std::vector<Hit> f, bool done, juce::String t)
            {
                juce::MessageManager::callAsync ([this, flag, ticket, f, done, t]
                {
                    if (! flag->load() || ticket != searchId) return;
                    hits = f;
                    status = done ? (hits.empty() ? juce::String ("RIEN TROUVE POUR : ") + t.toUpperCase() : juce::String (hits.size()) + " RESULTATS : CLIC POUR ECOUTER")
                                  : "RECHERCHE : " + t.toUpperCase() + " ... " + juce::String (hits.size());
                    list.updateContent(); list.repaint(); repaint();
                });
            };
            if (p.start (juce::StringArray { ytdlp.getFullPathName(), "--flat-playlist", "--no-warnings", "--print",
                                             "%(id)s\t%(title)s\t%(duration_string)s\t%(channel)s", "ytsearch25:" + t }, juce::ChildProcess::wantStdOut))
            {
                juce::String pendingLine;
                char buf[4096];
                for (;;)
                {
                    const int n = p.readProcessOutput (buf, sizeof (buf));
                    if (n <= 0) break;
                    pendingLine += juce::String::fromUTF8 (buf, n);
                    bool added = false;
                    while (pendingLine.containsChar ('\n'))
                    {
                        const auto line = pendingLine.upToFirstOccurrenceOf ("\n", false, false);
                        pendingLine = pendingLine.fromFirstOccurrenceOf ("\n", false, false);
                        auto f = juce::StringArray::fromTokens (line, "\t", {});
                        if (f.size() < 2 || f[0].isEmpty()) continue;
                        Hit h { "https://www.youtube.com/watch?v=" + f[0], f[1], {} };
                        if (f.size() > 2 && f[2] != "NA") h.info = f[2];
                        if (f.size() > 3 && f[3] != "NA") h.info += (h.info.isEmpty() ? "" : "   ") + f[3];
                        found.push_back (h); added = true;
                    }
                    if (added) publish (found, false, t);
                }
            }
            publish (found, true, t);
        });
    }
    int getNumRows() override { return (int) hits.size(); }
    void paintListBoxItem (int row, juce::Graphics& g, int w, int h, bool selected) override
    {
        if (row < 0 || row >= (int) hits.size()) return;
        g.setColour (selected ? sf::ink : sf::paper); g.fillRect (0, 0, w, h);
        g.setColour (selected ? sf::paper : sf::ink);
        g.setFont (sf::font (14.0f, true));
        g.drawText (hits[(size_t) row].title, 10, 0, w - 240, h, juce::Justification::centredLeft, true);
        g.setFont (sf::font (11.0f));
        g.drawText (hits[(size_t) row].info, w - 230, 0, 220, h, juce::Justification::centredRight, true);
        g.setColour (sf::ink); g.drawHorizontalLine (h - 1, 0.0f, (float) w);
    }
    void listBoxItemClicked (int row, const juce::MouseEvent&) override { pick (row); }
    void pick (int row)
    {
        if (row >= 0 && row < (int) hits.size() && onPick) { status = "LECTURE : " + hits[(size_t) row].title.toUpperCase(); repaint(); onPick (hits[(size_t) row].url, hits[(size_t) row].title); }
    }
    void returnKeyPressed (int row) override { pick (row); }

    juce::TextEditor field;
    juce::TextButton searchButton { "CHERCHER" }, closeButton { "FERMER" };
    juce::ListBox list;
    std::vector<Hit> hits;
    juce::String status { "ENTREE POUR CHERCHER. UN LIEN COLLE SE LIT DIRECTEMENT." };
    juce::Rectangle<int> statusArea;
    int searchId = 0;
    std::shared_ptr<std::atomic<bool>> alive = std::make_shared<std::atomic<bool>> (true);
};
