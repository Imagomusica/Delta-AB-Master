#pragma once
#include <juce_gui_basics/juce_gui_basics.h>

// SineForma house style: Helvetica, black and white, brutalist rules, Nagra-style knobs and levers.
namespace sf
{
    inline const juce::Colour ink   { 0xff000000 };
    inline const juce::Colour paper { 0xffffffff };
    inline const juce::Colour grey  { 0xff8a8a8a };

    inline juce::Font font (float size, bool bold = false)
    {
        return juce::Font (juce::FontOptions ("Helvetica", size, bold ? juce::Font::bold : juce::Font::plain));
    }

    // The Nagra knob of Dune, shared by every SineForma module: scale ticks on the panel, recessed round bowl,
    // flat tapered lever. fg = ink of the panel, bg = panel, dim = minor ticks.
    inline void drawNagraKnob (juce::Graphics& g, int x, int y, int w, int h, float pos, float startAngle, float endAngle,
                               bool bipolar, juce::Colour fg, juce::Colour bg, juce::Colour dim, bool enabled = true)
    {
        if (! enabled) { fg = fg.withAlpha (0.35f); dim = dim.withAlpha (0.35f); }
        const float r = (float) juce::jmin (w, h) * 0.5f - 1.0f;
        const float cx = (float) x + (float) w * 0.5f, cy = (float) y + (float) h * 0.5f;
        const float a = startAngle + pos * (endAngle - startAngle);
        const int nT = 11;
        for (int i = 0; i < nT; ++i)
        {
            const float t = (float) i / (float) (nT - 1), ang = startAngle + t * (endAngle - startAngle);
            const bool major = (i == 0 || i == nT - 1 || (bipolar && i == nT / 2) || i == nT / 2);
            const float r0 = r * (major ? 0.84f : 0.89f);
            g.setColour (major ? fg : dim);
            g.drawLine (cx + std::sin (ang) * r0, cy - std::cos (ang) * r0, cx + std::sin (ang) * r, cy - std::cos (ang) * r, major ? 1.6f : 1.0f);
        }
        const float rb = r * 0.76f;
        g.setGradientFill (juce::ColourGradient (fg.withAlpha (0.85f), cx - rb, cy - rb, fg.withAlpha (0.18f), cx + rb, cy + rb, false));
        g.fillEllipse (cx - rb, cy - rb, rb * 2.0f, rb * 2.0f);
        const float ri = rb * 0.86f;
        g.setGradientFill (juce::ColourGradient (bg, cx - ri, cy - ri, fg.withAlpha (0.16f), cx + ri, cy + ri, false));
        g.fillEllipse (cx - ri, cy - ri, ri * 2.0f, ri * 2.0f);
        g.setColour (bg.withAlpha (0.9f));
        g.drawEllipse (cx - ri, cy - ri, ri * 2.0f, ri * 2.0f, 1.0f);
        const float tip = ri * 0.98f, tail = ri * 0.30f, wHub = ri * 0.34f, wTip = ri * 0.12f;
        juce::Path lever;
        lever.startNewSubPath (tip, -wTip);
        lever.lineTo (tip, wTip);
        lever.lineTo (-tail, wHub);
        lever.lineTo (-tail, -wHub);
        lever.closeSubPath();
        lever.applyTransform (juce::AffineTransform::rotation (a - juce::MathConstants<float>::halfPi).translated (cx, cy));
        g.setGradientFill (juce::ColourGradient (fg, cx - rb, cy - rb, fg.withAlpha (0.55f), cx + rb, cy + rb, false));
        g.fillPath (lever);
        g.setColour (bg.withAlpha (0.7f));
        g.strokePath (lever, juce::PathStrokeType (0.9f));
        g.setColour (fg);
        g.drawLine (cx + std::sin (a) * ri * 0.15f, cy - std::cos (a) * ri * 0.15f, cx + std::sin (a) * ri * 0.92f, cy - std::cos (a) * ri * 0.92f, 0.8f);
        g.setColour (bg);
        g.fillEllipse (cx - ri * 0.1f, cy - ri * 0.1f, ri * 0.2f, ri * 0.2f);
    }

    struct Look : juce::LookAndFeel_V4
    {
        Look()
        {
            setColour (juce::ComboBox::backgroundColourId, paper);
            setColour (juce::ComboBox::textColourId, ink);
            setColour (juce::ComboBox::outlineColourId, ink);
            setColour (juce::ComboBox::arrowColourId, ink);
            setColour (juce::PopupMenu::backgroundColourId, paper);
            setColour (juce::PopupMenu::textColourId, ink);
            setColour (juce::PopupMenu::highlightedBackgroundColourId, ink);
            setColour (juce::PopupMenu::highlightedTextColourId, paper);
            setColour (juce::Label::textColourId, ink);
        }

        juce::Font getComboBoxFont (juce::ComboBox&) override { return font (13.0f, true); }
        juce::Font getPopupMenuFont() override               { return font (14.0f); }
        juce::Font getTextButtonFont (juce::TextButton&, int h) override { return font (juce::jmin (15.0f, h * 0.5f), true); }

        void drawComboBox (juce::Graphics& g, int w, int h, bool, int, int, int, int, juce::ComboBox&) override
        {
            g.fillAll (paper);
            g.setColour (ink);
            g.drawRect (0, 0, w, h, 2);
            juce::Path p;
            const float cx = (float) w - 14.0f, cy = (float) h * 0.5f;
            p.addTriangle (cx - 5.0f, cy - 3.0f, cx + 5.0f, cy - 3.0f, cx, cy + 4.0f);
            g.fillPath (p);
        }

        void positionComboBoxText (juce::ComboBox& b, juce::Label& l) override
        {
            l.setBounds (8, 1, b.getWidth() - 30, b.getHeight() - 2);
            l.setFont (getComboBoxFont (b));
        }

        void drawButtonBackground (juce::Graphics& g, juce::Button& b, const juce::Colour&, bool over, bool down) override
        {
            const bool on = b.getToggleState();
            auto r = b.getLocalBounds();
            g.setColour (on ? ink : paper);
            g.fillRect (r);
            g.setColour (ink);
            g.drawRect (r, over || down ? 3 : 2);
        }

        void drawButtonText (juce::Graphics& g, juce::TextButton& b, bool, bool) override
        {
            g.setColour (b.getToggleState() ? paper : ink);
            g.setFont (getTextButtonFont (b, b.getHeight()));
            g.drawFittedText (b.getButtonText(), b.getLocalBounds().reduced (4, 2), juce::Justification::centred, 1);
        }

        void drawRotarySlider (juce::Graphics& g, int x, int y, int w, int h, float pos, float a0, float a1, juce::Slider& s) override;
    };

    inline void Look::drawRotarySlider (juce::Graphics& g, int x, int y, int w, int h, float pos, float a0, float a1, juce::Slider& s)
    {
        drawNagraKnob (g, x, y, w, h, pos, a0, a1, s.getMinimum() < 0.0 && s.getMaximum() > 0.0, ink, paper, grey, s.isEnabled());
    }

    // module on/off switch: ON = black box, white text; OFF = outlined, crossed (bypassed, latency kept)
    struct Lever : juce::Button
    {
        explicit Lever (const juce::String& n) : juce::Button (n) { setClickingTogglesState (true); }
        void paintButton (juce::Graphics& g, bool over, bool) override
        {
            auto r = getLocalBounds().toFloat().reduced (1.0f);
            const bool on = ! getToggleState();
            g.setColour (ink);
            if (on) g.fillRect (r);
            else
            {
                g.setColour (paper); g.fillRect (r); g.setColour (ink);
                g.drawLine (r.getX(), r.getBottom(), r.getRight(), r.getY(), 1.0f);
            }
            g.drawRect (r, over ? 3.0f : 2.0f);
            g.setColour (on ? paper : ink);
            g.setFont (font (juce::jmin (15.0f, r.getHeight() * 0.48f), true));
            g.drawText (on ? "ON" : "OFF", r, juce::Justification::centred);
        }
    };
}
