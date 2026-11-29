#pragma once
// Piano roll y panel del sampler de las pistas MIDI.
// Se incluye desde UI.h (después de Theme y T()), antes de MainComponent.

// ---------------------------------------------------------------------------
// Piano roll de un item MIDI: clic = crear nota, arrastrar = mover, borde derecho = alargar,
// clic derecho o Supr = borrar. Con "Fijar escala" las notas solo caen en la escala elegida.
// ---------------------------------------------------------------------------
class PianoRollPanel : public Component, private Timer
{
public:
    PianoRollPanel (Engine& e, Track& t, MidiItem& i, std::function<void()> spaceFn, std::function<void()> changedFn)
        : eng (e), track (t), item (i), onSpace (std::move (spaceFn)), onChanged (std::move (changedFn))
    {
        setWantsKeyboardFocus (true);

        auto lab = [this] (Label& l, const String& s)
        {
            l.setText (s, dontSendNotification);
            l.setColour (Label::textColourId, Theme::get().text);
            l.setFont (Font (FontOptions (12.0f)));
            addAndMakeVisible (l);
        };
        lab (lGrid, T ("Rejilla"));
        lab (lRoot, T ("Tonalidad"));
        lab (lScale, T ("Escala"));
        lab (lLen, String());
        lab (lVel, T ("Velocidad"));

        static const char* gridNames[] = { "1/1", "1/2", "1/4", "1/8", "1/16", "1/32" };
        for (int k = 0; k < 6; ++k) gridBox.addItem (gridNames[k], k + 1);
        gridBox.setSelectedId (4, dontSendNotification);
        gridBox.onChange = [this] { repaint(); };
        gridBox.setScrollWheelEnabled (false);
        addAndMakeVisible (gridBox);

        for (int p = 0; p < 12; ++p) rootBox.addItem (MidiScale::pitchName (p), p + 1);
        rootBox.setSelectedId (track.scaleRoot.load() + 1, dontSendNotification);
        rootBox.onChange = [this] { track.scaleRoot = rootBox.getSelectedId() - 1; repaint(); };
        rootBox.setScrollWheelEnabled (false);
        addAndMakeVisible (rootBox);

        const auto& sn = MidiScale::names();
        for (int k = 0; k < sn.size(); ++k) scaleBox.addItem (sn[k], k + 1);
        scaleBox.setSelectedId (track.scaleType.load() + 1, dontSendNotification);
        scaleBox.onChange = [this] { track.scaleType = scaleBox.getSelectedId() - 1; repaint(); };
        scaleBox.setScrollWheelEnabled (false);
        addAndMakeVisible (scaleBox);

        lockBtn.setButtonText (T ("Fijar escala"));
        lockBtn.setTooltip (T ("Las notas que escribas o muevas se ajustan solas a la escala elegida"));
        lockBtn.setClickingTogglesState (true);
        lockBtn.setColour (TextButton::buttonOnColourId, Theme::get().accent);
        lockBtn.setToggleState (track.scaleLock.load(), dontSendNotification);
        lockBtn.onClick = [this] { track.scaleLock = lockBtn.getToggleState(); repaint(); };
        addAndMakeVisible (lockBtn);

        snapBtn.setButtonText (T ("Ajustar notas a la escala"));
        snapBtn.setTooltip (T ("Mueve todas las notas de este item a la nota más cercana de la escala"));
        snapBtn.onClick = [this] { snapAll(); };
        addAndMakeVisible (snapBtn);

        lenMinus.setButtonText ("-");
        lenMinus.setTooltip (T ("Item más corto (1 compás)"));
        lenMinus.onClick = [this] { item.lenBeats = jmax (4.0, std::ceil (item.lenBeats.load() / 4.0) * 4.0 - 4.0); updateLenLabel(); changed(); };
        addAndMakeVisible (lenMinus);

        lenPlus.setButtonText ("+");
        lenPlus.setTooltip (T ("Item más largo (1 compás)"));
        lenPlus.onClick = [this] { item.lenBeats = std::floor (item.lenBeats.load() / 4.0) * 4.0 + 4.0; updateLenLabel(); changed(); };
        addAndMakeVisible (lenPlus);

        importBtn.setButtonText (T ("Importar .mid"));
        importBtn.setTooltip (T ("Añade las notas de un archivo MIDI (loop) a este item"));
        importBtn.onClick = [this] { importMid(); };
        addAndMakeVisible (importBtn);

        velSlider.setSliderStyle (Slider::LinearHorizontal);
        velSlider.setTextBoxStyle (Slider::TextBoxRight, false, 40, 20);
        velSlider.setRange (1.0, 127.0, 1.0);
        velSlider.setValue (100.0, dontSendNotification);
        velSlider.setScrollWheelEnabled (false);
        velSlider.onValueChange = [this]
        {
            if (sel >= 0 && sel < (int) item.notes.size())
            {
                const int v = (int) velSlider.getValue();
                eng.editMidi ([this, v] { item.notes[(size_t) sel].vel = v; });
                changed();
            }
        };
        addAndMakeVisible (velSlider);

        updateLenLabel();
        setSize (940, 560);
        startTimerHz (30);
    }

    ~PianoRollPanel() override
    {
        stopTimer();
        releasePreview();
    }

    const MidiItem* getItem() const { return &item; }

    void resized() override
    {
        auto r = getLocalBounds().reduced (6, 4);
        auto row1 = r.removeFromTop (26);
        r.removeFromTop (4);
        auto row2 = r.removeFromTop (26);

        lGrid.setBounds (row1.removeFromLeft (52));
        gridBox.setBounds (row1.removeFromLeft (70));
        row1.removeFromLeft (12);
        lRoot.setBounds (row1.removeFromLeft (66));
        rootBox.setBounds (row1.removeFromLeft (64));
        row1.removeFromLeft (12);
        lScale.setBounds (row1.removeFromLeft (46));
        scaleBox.setBounds (row1.removeFromLeft (170));
        row1.removeFromLeft (12);
        lockBtn.setBounds (row1.removeFromLeft (100));
        row1.removeFromLeft (6);
        snapBtn.setBounds (row1.removeFromLeft (170));

        lenMinus.setBounds (row2.removeFromLeft (30));
        lLen.setBounds (row2.removeFromLeft (110));
        lenPlus.setBounds (row2.removeFromLeft (30));
        row2.removeFromLeft (16);
        lVel.setBounds (row2.removeFromLeft (70));
        velSlider.setBounds (row2.removeFromLeft (200));
        row2.removeFromLeft (16);
        importBtn.setBounds (row2.removeFromLeft (110));
    }

    // ------------------------------- dibujo -------------------------------
    void paint (Graphics& g) override
    {
        g.fillAll (Theme::get().panel);
        const auto area = gridArea();
        const int root = track.scaleRoot.load(), type = track.scaleType.load();
        const double step = gridBeats();
        const double lenB = item.lenBeats.load();

        // ---- teclado + filas ----
        const int rows = area.getHeight() / noteH + 2;
        {
            Graphics::ScopedSaveState ss (g);
            g.reduceClipRegion (area);

            for (int k = 0; k < rows; ++k)
            {
                const int n = topNote - k;
                if (n < 0 || n > 127) continue;
                const int y = area.getY() + k * noteH;
                const bool black = isBlack (n);
                const bool inSc = MidiScale::inScale (n, root, type);

                Colour c = black ? Colour (0xff1c1f24) : Colour (0xff262a31);
                if (inSc && type > 0) c = c.brighter (0.12f);
                if (! inSc) c = c.darker (0.35f);
                if (((n - root) % 12 + 12) % 12 == 0 && type >= 0) c = c.interpolatedWith (Theme::get().accent, 0.18f);
                g.setColour (c);
                g.fillRect (area.getX(), y, area.getWidth(), noteH);
                g.setColour (Colours::black.withAlpha (0.35f));
                g.drawHorizontalLine (y + noteH - 1, (float) area.getX(), (float) area.getRight());
            }

            // líneas verticales de la rejilla, de los tiempos y de los compases
            const double b0 = leftBeat, b1 = leftBeat + (double) area.getWidth() / pxPerBeat;
            const double fine = jmax (step, 0.125);
            for (double b = std::floor (b0 / fine) * fine; b <= b1; b += fine)
            {
                if (b < 0.0) continue;
                const int x = xForBeat (b);
                const bool bar = std::abs (std::fmod (b, 4.0)) < 1.0e-6;
                const bool beat = std::abs (std::fmod (b, 1.0)) < 1.0e-6;
                g.setColour (Colours::white.withAlpha (bar ? 0.28f : (beat ? 0.14f : 0.06f)));
                g.drawVerticalLine (x, (float) area.getY(), (float) area.getBottom());
            }

            // lo que pasa del final del item
            const int endX = xForBeat (lenB);
            if (endX < area.getRight())
            {
                g.setColour (Colours::black.withAlpha (0.55f));
                g.fillRect (jmax (endX, area.getX()), area.getY(), area.getRight() - jmax (endX, area.getX()), area.getHeight());
                g.setColour (Theme::get().accent);
                g.drawVerticalLine (endX, (float) area.getY(), (float) area.getBottom());
            }

            // notas
            for (size_t i = 0; i < item.notes.size(); ++i)
            {
                const auto r = noteRect (item.notes[i]);
                if (! r.intersects (area)) continue;
                const float v = (float) item.notes[i].vel / 127.0f;
                Colour c = Theme::get().accent.withMultipliedBrightness (0.65f + 0.45f * v);
                g.setColour (c);
                g.fillRect (r.reduced (0, 1));
                g.setColour ((int) i == sel ? Colours::white : Colours::black.withAlpha (0.7f));
                g.drawRect (r.reduced (0, 1));
            }

            // posición de reproducción dentro del item
            if ((bool) eng.playing)
            {
                const double spb = eng.samplesPerBeat();
                const double pb = (double) (eng.position.load() - item.startSample.load()) / spb;
                if (pb >= 0.0 && pb <= lenB)
                {
                    g.setColour (Colours::white.withAlpha (0.85f));
                    g.drawVerticalLine (xForBeat (pb), (float) area.getY(), (float) area.getBottom());
                }
            }
        }

        // ---- teclado de la izquierda ----
        {
            Graphics::ScopedSaveState ss (g);
            g.reduceClipRegion (area.getX() - keyW, area.getY(), keyW, area.getHeight());
            for (int k = 0; k < rows; ++k)
            {
                const int n = topNote - k;
                if (n < 0 || n > 127) continue;
                const int y = area.getY() + k * noteH;
                const bool black = isBlack (n);
                g.setColour (black ? Colour (0xff15171a) : Colour (0xffe9e9e6));
                g.fillRect (area.getX() - keyW, y, black ? keyW * 2 / 3 : keyW, noteH);
                g.setColour (Colours::black.withAlpha (0.5f));
                g.drawHorizontalLine (y + noteH - 1, (float) (area.getX() - keyW), (float) area.getX());
                if (MidiScale::inScale (n, root, type) && type > 0)
                {
                    g.setColour (Theme::get().accent);
                    g.fillRect (area.getX() - 5, y + 3, 3, noteH - 6);
                }
                if (n % 12 == 0 || n == heldKey)
                {
                    g.setColour (n == heldKey ? Theme::get().accent : Colours::black.withAlpha (0.75f));
                    g.setFont (10.0f);
                    g.drawText (MidiScale::noteName (n), area.getX() - 30, y, 26, noteH, Justification::centredRight);
                }
            }
        }

        // ---- regla (compases) ----
        {
            const Rectangle<int> ruler (area.getX(), area.getY() - rulerH, area.getWidth(), rulerH);
            g.setColour (Colour (0xff15171a));
            g.fillRect (ruler);
            Graphics::ScopedSaveState ss (g);
            g.reduceClipRegion (ruler);
            g.setFont (11.0f);
            const double b0 = leftBeat, b1 = leftBeat + (double) area.getWidth() / pxPerBeat;
            for (double b = std::floor (b0); b <= b1; b += 1.0)
            {
                if (b < 0.0) continue;
                const int x = xForBeat (b);
                const bool bar = std::fmod (b, 4.0) < 1.0e-6;
                g.setColour (Colours::white.withAlpha (bar ? 0.7f : 0.25f));
                g.drawVerticalLine (x, (float) (ruler.getY() + (bar ? 2 : 12)), (float) ruler.getBottom());
                if (bar) g.drawText (String ((int) (b / 4.0) + 1), x + 3, ruler.getY(), 40, 14, Justification::left);
            }
        }

        g.setColour (Colours::white.withAlpha (0.5f));
        g.setFont (11.0f);
        g.drawText (T ("Clic: crear nota · arrastrar: mover · borde derecho: alargar · clic derecho o Supr: borrar · Ctrl+rueda: zoom · Mayús+rueda: desplazar · Espacio: Play"),
                    6, getHeight() - 16, getWidth() - 12, 14, Justification::left);
    }

    // ------------------------------- ratón -------------------------------
    void mouseDown (const MouseEvent& e) override
    {
        grabKeyboardFocus();
        mode = None;
        const auto area = gridArea();

        if (e.x < area.getX() && e.y >= area.getY())          // teclado: suena la nota
        {
            const int n = noteAtY (e.y);
            if (n >= 0 && n <= 127)
            {
                heldKey = n;
                eng.previewNote (track, n, true, (int) velSlider.getValue());
                repaint();
            }
            return;
        }
        if (! area.contains (e.getPosition())) return;

        const int idx = noteIndexAt (e.getPosition());
        if (e.mods.isPopupMenu())
        {
            if (idx >= 0) deleteNote (idx);
            return;
        }

        if (idx >= 0)
        {
            sel = idx;
            const auto nt = item.notes[(size_t) idx];
            const auto r = noteRect (nt);
            mode = (e.x >= r.getRight() - 6 && r.getWidth() > 14) ? Resize : Move;
            grabBeat = beatAtX (e.x) - nt.start;
            velSlider.setValue (nt.vel, dontSendNotification);
            startPreview (nt.note, nt.vel);
        }
        else
        {
            const double step = gridBeats();
            const double b = jmax (0.0, std::floor (beatAtX (e.x) / step) * step);
            if (b >= item.lenBeats.load()) return;

            MidiNoteEv nt;
            nt.start = b;
            nt.len = step;
            nt.note = fixNote (noteAtY (e.y));
            nt.vel = (int) velSlider.getValue();
            eng.editMidi ([this, nt] { item.notes.push_back (nt); });
            sel = (int) item.notes.size() - 1;
            mode = Move;
            grabBeat = beatAtX (e.x) - b;
            startPreview (nt.note, nt.vel);
            changed();
        }
        repaint();
    }

    void mouseDrag (const MouseEvent& e) override
    {
        if (sel < 0 || sel >= (int) item.notes.size() || mode == None) return;
        const double step = gridBeats();
        const auto cur = item.notes[(size_t) sel];

        if (mode == Move)
        {
            const double nb = jmax (0.0, std::round ((beatAtX (e.x) - grabBeat) / step) * step);
            const int nn = fixNote (noteAtY (e.y));
            if (nb != cur.start || nn != cur.note)
            {
                const size_t k = (size_t) sel;
                eng.editMidi ([this, k, nb, nn] { item.notes[k].start = nb; item.notes[k].note = nn; });
                if (nn != previewNote) startPreview (nn, cur.vel);
                changed();
                repaint();
            }
        }
        else if (mode == Resize)
        {
            const double endB = std::round (beatAtX (e.x) / step) * step;
            const double nl = jmax (step, endB - cur.start);
            if (nl != cur.len)
            {
                const size_t k = (size_t) sel;
                eng.editMidi ([this, k, nl] { item.notes[k].len = nl; });
                changed();
                repaint();
            }
        }
    }

    void mouseUp (const MouseEvent&) override
    {
        mode = None;
        releasePreview();
        if (heldKey >= 0)
        {
            eng.previewNote (track, heldKey, false);
            heldKey = -1;
            repaint();
        }
    }

    void mouseWheelMove (const MouseEvent& e, const MouseWheelDetails& w) override
    {
        const auto area = gridArea();
        if (e.mods.isCtrlDown() || e.mods.isCommandDown())
            pxPerBeat = jlimit (16.0, 400.0, pxPerBeat * (w.deltaY > 0 ? 1.15 : 1.0 / 1.15));
        else if (e.mods.isShiftDown())
            leftBeat = jmax (0.0, leftBeat - (double) w.deltaY * 8.0);
        else
        {
            const int rows = area.getHeight() / noteH;
            topNote = jlimit (jmin (127, rows - 1), 127, topNote + (w.deltaY > 0 ? 3 : -3));
        }
        repaint();
    }

    bool keyPressed (const KeyPress& k) override
    {
        if (k == KeyPress::spaceKey) { if (onSpace) onSpace(); return true; }
        if (k == KeyPress::deleteKey || k == KeyPress::backspaceKey)
        {
            if (sel >= 0) deleteNote (sel);
            return true;
        }
        return false;
    }

private:
    enum Mode { None, Move, Resize };

    static constexpr int keyW = 56, rulerH = 20, noteH = 14, toolbarH = 64;

    Rectangle<int> gridArea() const
    {
        return { keyW, toolbarH + rulerH, jmax (10, getWidth() - keyW), jmax (10, getHeight() - toolbarH - rulerH - 18) };
    }

    static bool isBlack (int n)
    {
        const int pc = ((n % 12) + 12) % 12;
        return pc == 1 || pc == 3 || pc == 6 || pc == 8 || pc == 10;
    }

    double gridBeats() const
    {
        static const double v[] = { 4.0, 2.0, 1.0, 0.5, 0.25, 0.125 };
        return v[jlimit (0, 5, gridBox.getSelectedId() - 1)];
    }

    int xForBeat (double b) const { return gridArea().getX() + (int) std::floor ((b - leftBeat) * pxPerBeat); }
    double beatAtX (int x) const { return leftBeat + (double) (x - gridArea().getX()) / pxPerBeat; }
    int noteAtY (int y) const
    {
        const int k = (int) std::floor ((double) (y - gridArea().getY()) / (double) noteH);
        return jlimit (0, 127, topNote - k);
    }

    Rectangle<int> noteRect (const MidiNoteEv& n) const
    {
        const int x0 = xForBeat (n.start), x1 = xForBeat (n.start + n.len);
        const int y = gridArea().getY() + (topNote - n.note) * noteH;
        return { x0, y, jmax (4, x1 - x0), noteH };
    }

    int noteIndexAt (Point<int> p) const
    {
        for (int i = (int) item.notes.size() - 1; i >= 0; --i)
            if (noteRect (item.notes[(size_t) i]).contains (p)) return i;
        return -1;
    }

    // con "Fijar escala" la nota cae en la escala; si no, se deja como está
    int fixNote (int n) const
    {
        if (track.scaleLock.load() && track.scaleType.load() > 0)
            return MidiScale::snap (n, track.scaleRoot.load(), track.scaleType.load());
        return n;
    }

    void deleteNote (int idx)
    {
        if (idx < 0 || idx >= (int) item.notes.size()) return;
        eng.editMidi ([this, idx] { item.notes.erase (item.notes.begin() + idx); });
        sel = -1;
        changed();
        repaint();
    }

    void snapAll()
    {
        const int root = track.scaleRoot.load(), type = track.scaleType.load();
        eng.editMidi ([this, root, type]
        {
            for (auto& n : item.notes) n.note = MidiScale::snap (n.note, root, type);
        });
        changed();
        repaint();
    }

    void startPreview (int note, int vel)
    {
        releasePreview();
        previewNote = note;
        eng.previewNote (track, note, true, vel);
    }

    void releasePreview()
    {
        if (previewNote >= 0 && eng.hasTrack (&track)) eng.previewNote (track, previewNote, false);
        previewNote = -1;
    }

    void updateLenLabel()
    {
        const int bars = (int) std::ceil (item.lenBeats.load() / 4.0 - 1.0e-9);
        lLen.setText (String (bars) + (bars == 1 ? T (" compás") : T (" compases")), dontSendNotification);
    }

    void changed() { if (onChanged) onChanged(); }

    void timerCallback() override
    {
        const bool p = (bool) eng.playing;
        if (p || p != lastPlaying) { lastPlaying = p; repaint(); }
    }

    // ------------------------- importar archivo .mid -------------------------
    void importMid()
    {
        chooser = std::make_unique<FileChooser> (T ("Importar archivo MIDI"), File(), "*.mid;*.midi");
        SafePointer<PianoRollPanel> sp (this);
        chooser->launchAsync (FileBrowserComponent::openMode | FileBrowserComponent::canSelectFiles, [sp] (const FileChooser& fc)
        {
            auto* self = sp.getComponent();
            if (self == nullptr || fc.getResult() == File()) return;
            self->doImport (fc.getResult());
        });
    }

    void doImport (const File& f)
    {
        FileInputStream in (f);
        MidiFile mf;
        if (! in.openedOk() || ! mf.readFrom (in))
        {
            AlertWindow::showMessageBoxAsync (MessageBoxIconType::WarningIcon, "MIDI", T ("No se pudo leer ese archivo MIDI."));
            return;
        }
        const int tf = mf.getTimeFormat();
        if (tf <= 0)
        {
            AlertWindow::showMessageBoxAsync (MessageBoxIconType::WarningIcon, "MIDI", T ("Ese archivo MIDI usa un formato de tiempo no soportado."));
            return;
        }

        std::vector<MidiNoteEv> add;
        double endBeat = 0.0;
        for (int tr = 0; tr < mf.getNumTracks(); ++tr)
        {
            MidiMessageSequence seq (*mf.getTrack (tr));
            seq.updateMatchedPairs();
            for (int k = 0; k < seq.getNumEvents(); ++k)
            {
                auto* ev = seq.getEventPointer (k);
                if (! ev->message.isNoteOn()) continue;

                const double s = ev->message.getTimeStamp() / (double) tf;
                double e = s + 0.25;
                if (ev->noteOffObject != nullptr) e = ev->noteOffObject->message.getTimeStamp() / (double) tf;

                MidiNoteEv nt;
                nt.start = s;
                nt.len = jmax (0.03, e - s);
                nt.note = ev->message.getNoteNumber();
                nt.vel = jlimit (1, 127, (int) ev->message.getVelocity());
                add.push_back (nt);
                endBeat = jmax (endBeat, e);
            }
        }
        if (add.empty())
        {
            AlertWindow::showMessageBoxAsync (MessageBoxIconType::InfoIcon, "MIDI", T ("Ese archivo no tiene notas."));
            return;
        }

        eng.editMidi ([this, &add] { for (auto& n : add) item.notes.push_back (n); });
        const double newLen = std::ceil (endBeat / 4.0 - 1.0e-9) * 4.0;
        if (newLen > item.lenBeats.load()) item.lenBeats = newLen;
        updateLenLabel();
        sel = -1;
        changed();
        repaint();
    }

    Engine& eng;
    Track& track;
    MidiItem& item;
    std::function<void()> onSpace, onChanged;

    Label lGrid, lRoot, lScale, lLen, lVel;
    ComboBox gridBox, rootBox, scaleBox;
    TextButton lockBtn, snapBtn, lenMinus, lenPlus, importBtn;
    Slider velSlider;
    std::unique_ptr<FileChooser> chooser;

    int topNote = 84;             // nota más alta visible
    double leftBeat = 0.0;        // tiempo (en negras) del borde izquierdo
    double pxPerBeat = 64.0;
    int sel = -1;                 // nota seleccionada
    Mode mode = None;
    double grabBeat = 0.0;
    int previewNote = -1;         // nota de prueba sonando mientras se arrastra
    int heldKey = -1;             // tecla del teclado pulsada
    bool lastPlaying = false;
};

// ---------------------------------------------------------------------------
// Sampler de la pista MIDI: un sonido para tocar melodías en todo el teclado + sonidos sueltos por nota (drum pack)
// ---------------------------------------------------------------------------
class SamplerPanel : public Component
{
public:
    SamplerPanel (Engine& e, Track& t) : eng (e), track (t)
    {
        auto lab = [this] (Label& l, const String& s, float size, bool bold)
        {
            l.setText (s, dontSendNotification);
            l.setColour (Label::textColourId, Theme::get().text);
            l.setFont (Font (FontOptions (size, bold ? Font::bold : Font::plain)));
            addAndMakeVisible (l);
        };
        lab (hKey, T ("Sonido para melodías (suena en todo el teclado)"), 14.0f, true);
        lab (lKeyName, String(), 13.0f, false);
        lab (lRoot, T ("Nota original"), 12.0f, false);
        lab (hPads, T ("Drum pack (un sonido por nota)"), 14.0f, true);
        lab (hint, T ("Los sonidos del drum pack suenan enteros. Cambia la nota de cada uno con la lista; la pista usa estas notas en el piano roll."), 11.0f, false);
        hint.setColour (Label::textColourId, Colours::grey);

        btnKey.setButtonText (T ("Cargar sonido..."));
        btnKey.onClick = [this] { chooseKeySound(); };
        addAndMakeVisible (btnKey);

        btnKeyClear.setButtonText (T ("Quitar"));
        btnKeyClear.onClick = [this] { eng.samplerClearKey (track); refresh(); };
        addAndMakeVisible (btnKeyClear);

        btnKeyPlay.setButtonText (CharPointer_UTF8 ("\xE2\x96\xB6"));
        btnKeyPlay.setTooltip (T ("Escuchar el sonido"));
        btnKeyPlay.onClick = [this] { audition (track.sampler.rootNote); };
        addAndMakeVisible (btnKeyPlay);

        for (int n = 24; n <= 96; ++n) rootBox.addItem (MidiScale::noteName (n), n + 1);
        rootBox.setScrollWheelEnabled (false);
        rootBox.onChange = [this] { eng.samplerSetRoot (track, rootBox.getSelectedId() - 1); };
        addAndMakeVisible (rootBox);

        btnAddPads.setButtonText (T ("+ Añadir sonidos..."));
        btnAddPads.setTooltip (T ("Elige uno o varios sonidos: se asignan a notas libres desde C2"));
        btnAddPads.onClick = [this] { choosePads(); };
        addAndMakeVisible (btnAddPads);

        btnFolder.setButtonText (T ("Cargar carpeta (drum pack)..."));
        btnFolder.setTooltip (T ("Carga todos los sonidos de una carpeta, uno por nota desde C2"));
        btnFolder.onClick = [this] { chooseFolder(); };
        addAndMakeVisible (btnFolder);

        vp.setViewedComponent (&body, false);
        vp.setScrollBarsShown (true, false);
        addAndMakeVisible (vp);

        setSize (560, 460);
        refresh();
    }

    void resized() override
    {
        auto r = getLocalBounds().reduced (10);
        hKey.setBounds (r.removeFromTop (22));
        auto k = r.removeFromTop (28);
        btnKey.setBounds (k.removeFromLeft (130));
        k.removeFromLeft (6);
        btnKeyPlay.setBounds (k.removeFromLeft (30));
        k.removeFromLeft (6);
        btnKeyClear.setBounds (k.removeFromLeft (60));
        k.removeFromLeft (10);
        lKeyName.setBounds (k);
        r.removeFromTop (4);
        auto k2 = r.removeFromTop (26);
        lRoot.setBounds (k2.removeFromLeft (100));
        rootBox.setBounds (k2.removeFromLeft (80));
        r.removeFromTop (14);

        hPads.setBounds (r.removeFromTop (22));
        auto p = r.removeFromTop (28);
        btnAddPads.setBounds (p.removeFromLeft (160));
        p.removeFromLeft (6);
        btnFolder.setBounds (p.removeFromLeft (220));
        r.removeFromTop (4);
        hint.setBounds (r.removeFromBottom (30));
        vp.setBounds (r);
        layoutRows();
    }

    void paint (Graphics& g) override { g.fillAll (Theme::get().panel); }

private:
    struct PadRow : public Component
    {
        PadRow (SamplerPanel& o, int n, const String& nm) : owner (o), note (n)
        {
            play.setButtonText (CharPointer_UTF8 ("\xE2\x96\xB6"));
            play.onClick = [this] { owner.audition (note); };
            addAndMakeVisible (play);

            for (int k = 0; k <= 127; ++k) box.addItem (MidiScale::noteName (k), k + 1);
            box.setSelectedId (n + 1, dontSendNotification);
            box.setScrollWheelEnabled (false);
            box.onChange = [this]
            {
                const int to = box.getSelectedId() - 1;
                const int from = note;
                SafePointer<SamplerPanel> sp (&owner);
                MessageManager::callAsync ([sp, from, to]
                {
                    if (auto* s = sp.getComponent()) { s->eng.samplerMovePad (s->track, from, to); s->refresh(); }
                });
            };
            addAndMakeVisible (box);

            name.setText (nm, dontSendNotification);
            name.setColour (Label::textColourId, Theme::get().text);
            name.setInterceptsMouseClicks (false, false);
            addAndMakeVisible (name);

            del.setButtonText ("x");
            del.setTooltip (T ("Quitar este sonido"));
            del.onClick = [this]
            {
                const int nn = note;
                SafePointer<SamplerPanel> sp (&owner);
                MessageManager::callAsync ([sp, nn]
                {
                    if (auto* s = sp.getComponent()) { s->eng.samplerRemovePad (s->track, nn); s->refresh(); }
                });
            };
            addAndMakeVisible (del);
        }

        void resized() override
        {
            auto r = getLocalBounds().reduced (3, 2);
            play.setBounds (r.removeFromLeft (30));
            r.removeFromLeft (6);
            box.setBounds (r.removeFromLeft (80));
            r.removeFromLeft (8);
            del.setBounds (r.removeFromRight (28));
            name.setBounds (r);
        }

        void paint (Graphics& g) override
        {
            g.setColour (Theme::get().button.withAlpha (0.55f));
            g.fillRoundedRectangle (getLocalBounds().reduced (1).toFloat(), 4.0f);
        }

        SamplerPanel& owner;
        int note;
        TextButton play, del;
        ComboBox box;
        Label name;
    };

    static constexpr int rowH = 30;

    void audition (int note)
    {
        eng.previewNote (track, note, true, 110);
        SafePointer<SamplerPanel> sp (this);
        Timer::callAfterDelay (700, [sp, note]
        {
            if (auto* s = sp.getComponent()) s->eng.previewNote (s->track, note, false);
        });
    }

    void refresh()
    {
        lKeyName.setText (track.sampler.keySound != nullptr ? track.sampler.keySound->name : T ("(ninguno)"), dontSendNotification);
        rootBox.setSelectedId (track.sampler.rootNote + 1, dontSendNotification);

        rows.clear();
        for (auto& kv : track.sampler.pads)
        {
            if (kv.second == nullptr) continue;
            auto row = std::make_unique<PadRow> (*this, kv.first, kv.second->name);
            body.addAndMakeVisible (*row);
            rows.push_back (std::move (row));
        }
        layoutRows();
    }

    void layoutRows()
    {
        const int w = jmax (100, vp.getWidth() - vp.getScrollBarThickness());
        for (size_t i = 0; i < rows.size(); ++i)
            rows[i]->setBounds (0, (int) i * rowH, w, rowH);
        body.setSize (w, jmax (rowH, (int) rows.size() * rowH));
    }

    void failed (const StringArray& names)
    {
        if (names.isEmpty()) return;
        AlertWindow::showMessageBoxAsync (MessageBoxIconType::WarningIcon, T ("Sampler"),
                                          T ("No se pudo cargar:\n") + names.joinIntoString ("\n"));
    }

    void chooseKeySound()
    {
        chooser = std::make_unique<FileChooser> (T ("Elige un sonido de tus librerías"), File(), "*.wav;*.aif;*.aiff;*.flac;*.mp3;*.ogg");
        SafePointer<SamplerPanel> sp (this);
        chooser->launchAsync (FileBrowserComponent::openMode | FileBrowserComponent::canSelectFiles, [sp] (const FileChooser& fc)
        {
            auto* self = sp.getComponent();
            if (self == nullptr || fc.getResult() == File()) return;
            if (! self->eng.samplerSetKey (self->track, fc.getResult()))
                self->failed (StringArray (fc.getResult().getFileName()));
            self->refresh();
        });
    }

    int nextFreeNote (int from) const
    {
        int n = jmax (0, from);
        while (n < 127 && track.sampler.pads.count (n) > 0) ++n;
        return n;
    }

    void addPadFiles (const Array<File>& files)
    {
        StringArray bad;
        int note = 36;                 // C2
        for (auto& f : files)
        {
            note = nextFreeNote (note);
            if (note > 127) break;
            if (eng.samplerSetPad (track, note, f)) ++note;
            else bad.add (f.getFileName());
        }
        failed (bad);
        refresh();
    }

    void choosePads()
    {
        chooser = std::make_unique<FileChooser> (T ("Elige sonidos (puedes marcar varios)"), File(), "*.wav;*.aif;*.aiff;*.flac;*.mp3;*.ogg");
        SafePointer<SamplerPanel> sp (this);
        chooser->launchAsync (FileBrowserComponent::openMode | FileBrowserComponent::canSelectFiles
                                  | FileBrowserComponent::canSelectMultipleItems, [sp] (const FileChooser& fc)
        {
            auto* self = sp.getComponent();
            if (self == nullptr) return;
            self->addPadFiles (fc.getResults());
        });
    }

    void chooseFolder()
    {
        chooser = std::make_unique<FileChooser> (T ("Elige la carpeta del drum pack"), File());
        SafePointer<SamplerPanel> sp (this);
        chooser->launchAsync (FileBrowserComponent::openMode | FileBrowserComponent::canSelectDirectories, [sp] (const FileChooser& fc)
        {
            auto* self = sp.getComponent();
            if (self == nullptr || ! fc.getResult().isDirectory()) return;

            Array<File> found = fc.getResult().findChildFiles (File::findFiles, false, "*.wav;*.aif;*.aiff;*.flac;*.mp3;*.ogg");
            found.sort();
            if (found.size() > 64) found.removeRange (64, found.size() - 64);
            self->addPadFiles (found);
        });
    }

    Engine& eng;
    Track& track;
    Label hKey, lKeyName, lRoot, hPads, hint;
    TextButton btnKey, btnKeyClear, btnKeyPlay, btnAddPads, btnFolder;
    ComboBox rootBox;
    std::vector<std::unique_ptr<PadRow>> rows;      // antes que 'body' y 'vp'
    Component body;
    Viewport vp;
    std::unique_ptr<FileChooser> chooser;
};
