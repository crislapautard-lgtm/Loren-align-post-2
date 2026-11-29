#pragma once
#include <JuceHeader.h>
#include <map>

using namespace juce;

// ---------------------------------------------------------------------------
// Pista MIDI: notas, items MIDI, escalas y un sampler sencillo (sonido para melodías + drum pack).
// ---------------------------------------------------------------------------

// Una nota. Las posiciones están en negras (beats) relativas al inicio del item MIDI.
struct MidiNoteEv
{
    double start = 0.0;
    double len = 1.0;
    int note = 60;          // 0..127 (60 = Do central, C4)
    int vel = 100;          // 1..127
};

// Un "item MIDI" (un recuadro en la línea de tiempo donde se escriben las notas en el piano roll).
// Las notas solo se cambian con el lock del Engine tomado (el hilo de audio las lee).
struct MidiItem
{
    String name { "MIDI" };
    std::atomic<int64> startSample { 0 };
    std::atomic<double> lenBeats { 4.0 };
    std::vector<MidiNoteEv> notes;
};

// ---------------------------------------------------------------------------
// Escalas
// ---------------------------------------------------------------------------
namespace MidiScale
{
    inline const StringArray& names()
    {
        static const StringArray n = []
        {
            StringArray s;
            s.add (String::fromUTF8 ("Crom\xC3\xA1tica (todas)"));
            s.add ("Mayor");
            s.add ("Menor natural");
            s.add (String::fromUTF8 ("Menor arm\xC3\xB3nica"));
            s.add (String::fromUTF8 ("Pentat\xC3\xB3nica mayor"));
            s.add (String::fromUTF8 ("Pentat\xC3\xB3nica menor"));
            s.add (String::fromUTF8 ("Blues"));
            s.add (String::fromUTF8 ("D\xC3\xB3rica"));
            s.add ("Frigia");
            s.add ("Lidia");
            s.add (String::fromUTF8 ("Mixolidia"));
            return s;
        }();
        return n;
    }

    inline const std::vector<std::vector<int>>& table()
    {
        static const std::vector<std::vector<int>> t =
        {
            { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11 },   // cromática
            { 0, 2, 4, 5, 7, 9, 11 },                    // mayor
            { 0, 2, 3, 5, 7, 8, 10 },                    // menor natural
            { 0, 2, 3, 5, 7, 8, 11 },                    // menor armónica
            { 0, 2, 4, 7, 9 },                           // pentatónica mayor
            { 0, 3, 5, 7, 10 },                          // pentatónica menor
            { 0, 3, 5, 6, 7, 10 },                       // blues
            { 0, 2, 3, 5, 7, 9, 10 },                    // dórica
            { 0, 1, 3, 5, 7, 8, 10 },                    // frigia
            { 0, 2, 4, 6, 7, 9, 11 },                    // lidia
            { 0, 2, 4, 5, 7, 9, 10 }                     // mixolidia
        };
        return t;
    }

    inline bool inScale (int note, int root, int type)
    {
        if (type <= 0 || type >= (int) table().size()) return true;
        const int pc = ((note - root) % 12 + 12) % 12;
        for (int s : table()[(size_t) type])
            if (s == pc) return true;
        return false;
    }

    // La nota de la escala más cercana (si hay empate, la de abajo)
    inline int snap (int note, int root, int type)
    {
        if (inScale (note, root, type)) return note;
        for (int d = 1; d < 12; ++d)
        {
            if (note - d >= 0 && inScale (note - d, root, type)) return note - d;
            if (note + d <= 127 && inScale (note + d, root, type)) return note + d;
        }
        return note;
    }

    inline String pitchName (int pc)
    {
        static const char* n[] = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
        return n[((pc % 12) + 12) % 12];
    }

    // Do central (60) = C4
    inline String noteName (int note)
    {
        return pitchName (note) + String (note / 12 - 1);
    }
}

// ---------------------------------------------------------------------------
// Sampler: un sonido que se toca en todo el teclado (para melodías) y/o sonidos sueltos asignados a notas
// concretas (drum pack). Todo se cambia con el lock del Engine; el audio lo lee con ese lock tomado.
// ---------------------------------------------------------------------------
struct SamplerSound
{
    String name;
    File file;
    AudioBuffer<float> audio;       // 2 canales, ya en la frecuencia del motor
};

class Sampler
{
public:
    std::unique_ptr<SamplerSound> keySound;                  // sonido de las melodías (cambia de tono con la nota)
    int rootNote = 60;                                       // nota con la que suena a su tono original
    std::map<int, std::unique_ptr<SamplerSound>> pads;       // nota -> sonido (drum pack: suena entero, sin cambiar el tono)

    bool hasSounds() const { return keySound != nullptr || ! pads.empty(); }

    void prepare (double sr)
    {
        sampleRate = sr;
        relStep = (float) (1.0 / jmax (1.0, 0.02 * sr));       // release de 20 ms
    }

    void allOff()
    {
        for (auto& v : voices) v.active = false;
    }

    // Suma el sonido de las notas del bloque (con sus posiciones) en 'out'
    void process (AudioBuffer<float>& out, int n, const MidiBuffer& midi)
    {
        int done = 0;
        for (const auto meta : midi)
        {
            const int at = jlimit (done, n, meta.samplePosition);
            if (at > done) { render (out, done, at - done); done = at; }

            const auto m = meta.getMessage();
            if (m.isNoteOn())            noteOn (m.getNoteNumber(), m.getVelocity());
            else if (m.isNoteOff())      noteOff (m.getNoteNumber());
            else if (m.isAllNotesOff())  releaseAll();
            else if (m.isAllSoundOff())  allOff();
        }
        if (done < n) render (out, done, n - done);
    }

private:
    struct Voice
    {
        const SamplerSound* sound = nullptr;
        double pos = 0.0, ratio = 1.0;
        float gain = 0.0f, env = 1.0f;
        int note = -1;
        bool active = false, releasing = false, oneShot = false;
    };

    void noteOn (int note, int vel)
    {
        const SamplerSound* snd = nullptr;
        double ratio = 1.0;
        bool one = false;

        auto it = pads.find (note);
        if (it != pads.end() && it->second != nullptr)
        {
            snd = it->second.get();
            one = true;
        }
        else if (keySound != nullptr)
        {
            snd = keySound.get();
            ratio = std::pow (2.0, (double) (note - rootNote) / 12.0);
        }
        if (snd == nullptr || snd->audio.getNumSamples() < 2) return;

        Voice* v = nullptr;
        for (auto& x : voices) if (! x.active) { v = &x; break; }
        if (v == nullptr) for (auto& x : voices) if (x.releasing) { v = &x; break; }
        if (v == nullptr) { v = &voices[(size_t) (steal++ % maxVoices)]; }

        v->sound = snd;
        v->pos = 0.0;
        v->ratio = ratio;
        v->gain = 0.15f + 0.85f * (float) jlimit (1, 127, vel) / 127.0f;
        v->env = 1.0f;
        v->note = note;
        v->oneShot = one;
        v->releasing = false;
        v->active = true;
    }

    void noteOff (int note)
    {
        for (auto& v : voices)
            if (v.active && v.note == note && ! v.oneShot) v.releasing = true;     // los sonidos del drum pack suenan enteros
    }

    void releaseAll()
    {
        for (auto& v : voices)
            if (v.active && ! v.oneShot) v.releasing = true;
    }

    void render (AudioBuffer<float>& out, int start, int count)
    {
        float* L = out.getWritePointer (0, start);
        float* R = out.getWritePointer (1, start);

        for (auto& v : voices)
        {
            if (! v.active || v.sound == nullptr) continue;
            const auto& a = v.sound->audio;
            const int len = a.getNumSamples();
            const float* sl = a.getReadPointer (0);
            const float* sr2 = a.getReadPointer (1);

            for (int i = 0; i < count; ++i)
            {
                const int i0 = (int) v.pos;
                if (i0 >= len - 1) { v.active = false; break; }

                const float fr = (float) (v.pos - (double) i0);
                const float l = sl[i0] + (sl[i0 + 1] - sl[i0]) * fr;
                const float r = sr2[i0] + (sr2[i0 + 1] - sr2[i0]) * fr;
                const float g = v.gain * v.env;

                if (v.releasing)
                {
                    v.env -= relStep;
                    if (v.env <= 0.0f) { v.active = false; break; }
                }

                L[i] += l * g;
                R[i] += r * g;
                v.pos += v.ratio;
            }
        }
    }

    static constexpr int maxVoices = 32;
    Voice voices[maxVoices];
    int steal = 0;
    double sampleRate = 44100.0;
    float relStep = 0.002f;
};
