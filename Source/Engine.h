#pragma once
#include <set>
#include <JuceHeader.h>
#include <atomic>
#include <vector>
#include <memory>
#include "PluginHost.h"
#include "Mp3Writer.h"
#include "Midi.h"

using namespace juce;

// ---------------------------------------------------------------------------
// Clip: un trozo de audio en la línea de tiempo (estéreo, ya remuestreado).
// ---------------------------------------------------------------------------
struct Track;
struct Clip
{
    ~Clip();
    std::unique_ptr<Track> fx;                 // efectos del propio clip (opcional); es una 'pista' interna que solo guarda plugins
    String name;
    File file;
    AudioBuffer<float> audio;                 // siempre 2 canales
    std::atomic<int64> startSample { 0 };
    std::atomic<int64> srcOffset { 0 };       // muestra del archivo original donde empieza este clip (recorte/división)
    std::atomic<int> fadeInSamples { 0 };     // duración del fade in (0 = sin fade)
    std::atomic<int> fadeOutSamples { 0 };    // duración del fade out (0 = sin fade)
    std::atomic<float> gain { 1.0f };         // volumen del clip (perilla del clip), 1.0 = 0 dB
    std::unique_ptr<AudioThumbnail> thumb;
};

// ---------------------------------------------------------------------------
// Automatización: una envolvente es una curva de puntos (valores normalizados 0..1)
// que controla volumen, pan, mute, un parámetro de un plugin o su bypass.
// ---------------------------------------------------------------------------
enum EnvTarget { envVolume = 0, envPan = 1, envMute = 2, envParam = 3, envBypass = 4 };

// Escala del volumen en las envolventes: -60 dB .. +6 dB (centro de la curva en -12 dB, como los faders)
inline NormalisableRange<double> volumeRange()
{
    NormalisableRange<double> r (-60.0, 6.0);
    r.setSkewForCentre (-12.0);
    return r;
}

inline float envToGain (float norm)
{
    return Decibels::decibelsToGain ((float) volumeRange().convertFrom0to1 ((double) norm), -60.0f);
}

struct EnvPoint
{
    int64 sample = 0;
    float value = 0.0f;
};

struct Envelope
{
    int target = envVolume;
    AudioPluginInstance* plugin = nullptr;        // solo para envParam / envBypass
    AudioProcessorParameter* param = nullptr;     // solo para envParam
    int paramIndex = -1;
    String name;

    std::atomic<bool> active { true };            // si está desactivada, se ignora (los puntos se conservan)
    bool visible = false;                         // solo interfaz: mostrar la franja bajo la pista
    int laneH = 72;                               // solo interfaz: alto del carril (lo elige el usuario)
    std::vector<EnvPoint> points;                 // ordenados por muestra
    float lastApplied = -1.0f;                    // solo hilo de audio: último valor enviado al plugin

    // Mute y bypass son de tipo escalón (encendido/apagado); el resto interpola en línea recta.
    bool isStep() const { return target == envMute || target == envBypass; }

    bool hasEffect() const { return active.load() && ! points.empty(); }

    float valueAt (int64 s) const
    {
        const size_t n = points.size();
        if (n == 0) return 0.0f;
        if (s <= points.front().sample) return points.front().value;
        if (s >= points.back().sample)  return points.back().value;

        size_t lo = 0, hi = n - 1;                    // lo: último punto con muestra <= s
        while (hi - lo > 1)
        {
            const size_t mid = (lo + hi) / 2;
            if (points[mid].sample <= s) lo = mid; else hi = mid;
        }

        const auto& a = points[lo];
        const auto& b = points[hi];
        if (isStep()) return a.value;

        const double t = (double) (s - a.sample) / (double) jmax<int64> (1, b.sample - a.sample);
        return (float) (a.value + (b.value - a.value) * t);
    }
};

using PluginList = std::vector<std::unique_ptr<AudioPluginInstance>>;
using EnvList = std::vector<std::unique_ptr<Envelope>>;

// ---------------------------------------------------------------------------
// Track: pista con clips, cadena de plugins, volumen, pan, mute/solo/armado.
// ---------------------------------------------------------------------------
struct Track
{
    String name { "Pista" };
    std::vector<std::unique_ptr<Clip>> clips;
    std::vector<std::unique_ptr<AudioPluginInstance>> plugins;
    std::vector<AudioPluginInstance*> fxOff;           // plugins apagados (bypass); solo se cambia con el lock del Engine
    EnvList envs;                                      // automatización de la pista y de sus plugins
    float lastGL = -1.0f, lastGR = -1.0f;              // solo hilo de audio: ganancias del bloque anterior (rampa)

    std::atomic<float> gain { 1.0f }, pan { 0.0f }, peakL { 0.0f }, peakR { 0.0f };
    std::atomic<bool> mute { false }, solo { false }, armed { false };
    std::atomic<int> inputChannel { 0 };
    std::atomic<uint32> color { 0 };                   // color de la pista (ARGB); 0 = el color por defecto
    std::atomic<int> uiHeight { 96 };                  // alto de la pista en pantalla (lo elige el usuario)

    // Pista MIDI: items con notas (piano roll) que tocan un instrumento VST (primer plugin que acepta MIDI) y/o el sampler propio
    std::atomic<bool> isMidi { false };
    std::vector<std::unique_ptr<MidiItem>> midiItems;  // solo se cambia con el lock del Engine
    Sampler sampler;
    MidiMessageCollector preview;                      // notas de prueba (teclado del piano roll), de la interfaz al audio
    bool midiWasPlaying = false;                       // solo hilo de audio: para apagar las notas al parar
    std::atomic<int> scaleRoot { 0 }, scaleType { 0 }; // escala del piano roll (tonalidad 0 = C; tipo 0 = cromática)
    std::atomic<bool> scaleLock { false };             // fijar la escala: las notas se ajustan a ella

    // Input FX: efectos que se aplican a la entrada de la tarjeta ANTES de grabar (la grabación sale con ellos)
    std::vector<std::unique_ptr<AudioPluginInstance>> inputPlugins;
    std::atomic<bool> monitor { false };               // escuchar la entrada (con Input FX) mientras la pista está armada
    AudioBuffer<float> inBuf;                          // 8 canales de trabajo para la entrada

    // Buses y envíos
    std::atomic<bool> isBus { false };                 // true = pista de bus (recibe audio de otras pistas)
    std::atomic<Track*> outputBus { nullptr };         // a qué bus va la salida (nullptr = Master)

    // Envíos post-fader: una pista o un bus puede enviar a cualquier número de buses (un envío por bus destino).
    // La lista solo se cambia con el lock del Engine tomado; el nivel es atómico (se mueve sin lock).
    struct Send
    {
        std::atomic<Track*> target { nullptr };
        std::atomic<float> level { 1.0f };             // volumen del envío (ganancia lineal)
        std::atomic<float> pan { 0.0f };               // paneo del envío (-1 izquierda .. +1 derecha)
        std::atomic<bool> mute { false };              // silenciar solo este envío
    };
    std::vector<std::unique_ptr<Send>> sends;
    int busRank = -1;                                  // orden de proceso del bus (solo con el lock): un bus solo envía a rangos mayores

    AudioBuffer<float> buf;                   // 8 canales de trabajo
    std::unique_ptr<AudioFormatWriter::ThreadedWriter> writer;
    File recFile;
};

inline Clip::~Clip() = default;

// ---------------------------------------------------------------------------
// Engine: dispositivo de audio (WASAPI / DirectSound / ASIO), transporte,
// mezcla, grabación, plugins y proyecto.
// ---------------------------------------------------------------------------
class Engine : public AudioIODeviceCallback, public AudioPlayHead
{
public:
    Engine() : thumbCache (32), writerThread ("La Pauta Writer")
    {
        formats.registerBasicFormats();   // WAV, AIFF, FLAC, OGG, MP3 (lectura) ...
        writerThread.startThread();
        mix.setSize (8, maxBlock);   // 2 canales de salida + canales extra que algunos plugins piden
        clipFxBuf.setSize (8, maxBlock);
    }

    ~Engine() override
    {
        deviceManager.removeAudioCallback (this);
        writerThread.stopThread (2000);
    }

    // Devuelve "" si todo bien, o el error del dispositivo.
    String start()
    {
        auto err = deviceManager.initialiseWithDefaultDevices (8, 2);
        deviceManager.addAudioCallback (this);
        return err;
    }

    // ------------------------------ Pistas ---------------------------------
    Track* addTrack (const String& name, bool bus = false)
    {
        auto t = std::make_unique<Track>();
        t->name = name;
        t->isBus = bus;
        t->buf.setSize (8, maxBlock);
        t->inBuf.setSize (8, maxBlock);
        auto* raw = t.get();
        const SpinLock::ScopedLockType sl (lock);
        tracks.push_back (std::move (t));
        rebuildBusOrder();
        return raw;
    }

    // ------------------------- Pistas MIDI -------------------------
    Track* addMidiTrack (const String& name)
    {
        auto* t = addTrack (name);
        t->sampler.prepare (sampleRate);
        t->preview.reset (sampleRate);
        t->isMidi = true;
        return t;
    }

    double samplesPerBeat() const { return 60.0 / jmax (1.0, bpm.load()) * sampleRate; }

    // Cambios en notas / sampler desde la interfaz: se hacen con el lock tomado
    void editMidi (const std::function<void()>& fn)
    {
        const SpinLock::ScopedLockType sl (lock);
        fn();
    }

    MidiItem* attachMidiItem (Track& t, std::unique_ptr<MidiItem> it)
    {
        auto* raw = it.get();
        const SpinLock::ScopedLockType sl (lock);
        t.midiItems.push_back (std::move (it));
        return raw;
    }

    MidiItem* addMidiItem (Track& t, int64 startSample, double lenBeats)
    {
        auto it = std::make_unique<MidiItem>();
        it->startSample = jmax<int64> (0, startSample);
        it->lenBeats = jmax (1.0, lenBeats);
        return attachMidiItem (t, std::move (it));
    }

    // Copia del item colocada justo después del original
    MidiItem* duplicateMidiItem (Track& t, const MidiItem* src)
    {
        auto it = std::make_unique<MidiItem>();
        it->name = src->name;
        it->lenBeats = src->lenBeats.load();
        it->startSample = src->startSample.load() + (int64) (src->lenBeats.load() * samplesPerBeat());
        it->notes = src->notes;
        return attachMidiItem (t, std::move (it));
    }

    void removeMidiItem (Track& t, MidiItem* it)
    {
        std::unique_ptr<MidiItem> dead;
        {
            const SpinLock::ScopedLockType sl (lock);
            for (size_t i = 0; i < t.midiItems.size(); ++i)
                if (t.midiItems[i].get() == it)
                {
                    dead = std::move (t.midiItems[i]);
                    t.midiItems.erase (t.midiItems.begin() + (long) i);
                    break;
                }
        }
    }

    bool hasMidiItem (Track* t, const MidiItem* it) const
    {
        if (t == nullptr || ! hasTrack (t)) return false;
        for (auto& x : t->midiItems) if (x.get() == it) return true;
        return false;
    }

    // Suena una nota de prueba (tecla del piano roll) por el instrumento / sampler de la pista
    void previewNote (Track& t, int note, bool on, int vel = 100)
    {
        auto m = on ? MidiMessage::noteOn (1, note, (uint8) jlimit (1, 127, vel)) : MidiMessage::noteOff (1, note);
        m.setTimeStamp (Time::getMillisecondCounterHiRes() * 0.001);
        t.preview.addMessageToQueue (m);
    }

    // --- sampler de la pista ---
    std::unique_ptr<SamplerSound> loadSamplerSound (const File& f)
    {
        auto c = loadClip (f);
        if (c == nullptr) return nullptr;
        auto s = std::make_unique<SamplerSound>();
        s->name = f.getFileNameWithoutExtension();
        s->file = f;
        s->audio = std::move (c->audio);
        return s;
    }

    bool samplerSetKey (Track& t, const File& f)
    {
        auto s = loadSamplerSound (f);
        if (s == nullptr) return false;
        std::unique_ptr<SamplerSound> old;
        {
            const SpinLock::ScopedLockType sl (lock);
            t.sampler.allOff();
            old = std::move (t.sampler.keySound);
            t.sampler.keySound = std::move (s);
        }
        return true;
    }

    void samplerClearKey (Track& t)
    {
        std::unique_ptr<SamplerSound> old;
        const SpinLock::ScopedLockType sl (lock);
        t.sampler.allOff();
        old = std::move (t.sampler.keySound);
    }

    void samplerSetRoot (Track& t, int root)
    {
        const SpinLock::ScopedLockType sl (lock);
        t.sampler.rootNote = jlimit (0, 127, root);
    }

    bool samplerSetPad (Track& t, int note, const File& f)
    {
        auto s = loadSamplerSound (f);
        if (s == nullptr) return false;
        std::unique_ptr<SamplerSound> old;
        {
            const SpinLock::ScopedLockType sl (lock);
            t.sampler.allOff();
            auto& slot = t.sampler.pads[jlimit (0, 127, note)];
            old = std::move (slot);
            slot = std::move (s);
        }
        return true;
    }

    void samplerRemovePad (Track& t, int note)
    {
        std::unique_ptr<SamplerSound> old;
        const SpinLock::ScopedLockType sl (lock);
        t.sampler.allOff();
        auto it = t.sampler.pads.find (note);
        if (it != t.sampler.pads.end()) { old = std::move (it->second); t.sampler.pads.erase (it); }
    }

    void samplerMovePad (Track& t, int from, int to)
    {
        to = jlimit (0, 127, to);
        if (from == to) return;
        std::unique_ptr<SamplerSound> old;
        const SpinLock::ScopedLockType sl (lock);
        t.sampler.allOff();
        auto it = t.sampler.pads.find (from);
        if (it == t.sampler.pads.end()) return;
        auto snd = std::move (it->second);
        t.sampler.pads.erase (it);
        auto& slot = t.sampler.pads[to];
        old = std::move (slot);
        slot = std::move (snd);
    }

    void removeTrack (Track* t)
    {
        clearUndo();      // los pasos guardados apuntan a clips y automatizaciones de esta pista
        std::unique_ptr<Track> dead;
        {
            const SpinLock::ScopedLockType sl (lock);
            for (size_t i = 0; i < tracks.size(); ++i)
                if (tracks[i].get() == t)
                {
                    // quitar cualquier ruta o envío que apunte a la pista eliminada
                    for (auto& o : tracks)
                    {
                        if (o->outputBus.load() == t) o->outputBus = nullptr;
                        for (size_t k = o->sends.size(); k-- > 0;)
                            if (o->sends[k]->target.load() == t)
                                o->sends.erase (o->sends.begin() + (long) k);
                    }
                    dead = std::move (tracks[i]);
                    tracks.erase (tracks.begin() + (long) i);
                    rebuildBusOrder();
                    break;
                }
        }
        // 'dead' se destruye aquí, fuera del hilo de audio y fuera del lock.
    }

    bool hasTrack (Track* t) const
    {
        for (auto& x : tracks)
        {
            if (x.get() == t) return true;
            for (auto& c : x->clips)
                if (c->fx != nullptr && c->fx.get() == t) return true;    // la cadena de FX de un clip también cuenta
        }
        return false;
    }

    // ¿Es la cadena interna de FX de un clip (y no una pista de verdad)?
    bool isClipChain (Track* t) const
    {
        if (t == nullptr) return false;
        for (auto& x : tracks)
            for (auto& c : x->clips)
                if (c->fx != nullptr && c->fx.get() == t) return true;
        return false;
    }

    // Cadena de efectos de un clip (se crea al primer uso). Solo desde el hilo principal.
    Track& clipFx (Clip& c)
    {
        if (c.fx == nullptr)
        {
            auto h = std::make_unique<Track>();
            h->name = c.name;
            const SpinLock::ScopedLockType sl (lock);
            c.fx = std::move (h);
        }
        return *c.fx;
    }

    // ¿existe todavía este plugin en alguna parte del proyecto?
    bool pluginAlive (const AudioPluginInstance* p) const
    {
        for (auto& x : masterPlugins) if (x.get() == p) return true;
        for (auto& t : tracks)
        {
            for (auto& x : t->plugins) if (x.get() == p) return true;
            for (auto& x : t->inputPlugins) if (x.get() == p) return true;
            for (auto& c : t->clips)
                if (c->fx != nullptr)
                    for (auto& x : c->fx->plugins) if (x.get() == p) return true;
        }
        return false;
    }

    // Quita el audio de un clip que queda debajo de otro (al soltar un audio encima para reemplazarlo)
    void removeClipsUnder (Track& t, Clip* keep)
    {
        const int64 a = keep->startSample.load(), b = a + keep->audio.getNumSamples();
        std::vector<Clip*> victims;
        for (auto& c : t.clips)
            if (c.get() != keep)
            {
                const int64 s = c->startSample.load(), en = s + c->audio.getNumSamples();
                if (jmin (b, en) - jmax (a, s) > (en - s) / 2) victims.push_back (c.get());   // cubierto en más de la mitad
            }
        for (auto* v : victims)
        {
            std::unique_ptr<Clip> dead;
            {
                const SpinLock::ScopedLockType sl (lock);
                for (size_t i = 0; i < t.clips.size(); ++i)
                    if (t.clips[i].get() == v) { dead = std::move (t.clips[i]); t.clips.erase (t.clips.begin() + (long) i); break; }
            }
            retire (std::move (dead));
        }
    }

    // Clips de la pista que quedarían cubiertos (más de la mitad) por 'c'
    int countCoveredBy (Track& t, Clip* c) const
    {
        const int64 a = c->startSample.load(), b = a + c->audio.getNumSamples();
        int n = 0;
        for (auto& o : t.clips)
            if (o.get() != c)
            {
                const int64 s = o->startSample.load(), en = s + o->audio.getNumSamples();
                if (jmin (b, en) - jmax (a, s) > (en - s) / 2) ++n;
            }
        return n;
    }

    int indexOf (Track* t) const
    {
        for (size_t i = 0; i < tracks.size(); ++i)
            if (tracks[i].get() == t) return (int) i;
        return -1;
    }

    std::vector<Track*> busList() const
    {
        std::vector<Track*> v;
        for (auto& t : tracks) if (t->isBus.load()) v.push_back (t.get());
        return v;
    }

    // ------------------------ Envíos entre pistas y buses -------------------
    // ¿Puede 'from' enviar a 'to'? No si 'to' no es un bus, si es el mismo, o si 'to' ya le envía (directa o
    // indirectamente) a 'from': eso sería un lazo de realimentación infinito.
    bool canSend (const Track* from, const Track* to) const
    {
        if (from == nullptr || to == nullptr || from == to || ! to->isBus.load()) return false;
        return ! reaches (to, from);
    }

    // Nivel (ganancia lineal) del envío from -> to; 0 si no hay envío.
    float getSendLevel (const Track* from, const Track* to) const
    {
        for (auto& s : from->sends)
            if (s->target.load() == to) return s->level.load();
        return 0.0f;
    }

    Track::Send* getSend (const Track* from, const Track* to) const
    {
        for (auto& sd : from->sends)
            if (sd->target.load() == to) return sd.get();
        return nullptr;
    }

    // Crea el envío from -> to (o cambia su volumen si ya existe). Devuelve false si no está permitido (lazo / no es un bus).
    bool setSendLevel (Track* from, Track* to, float level)
    {
        if (auto* sd = getSend (from, to)) { sd->level = jmax (0.0f, level); return true; }
        if (! canSend (from, to)) return false;

        auto ns = std::make_unique<Track::Send>();
        ns->target = to;
        ns->level = jmax (0.0f, level);
        const SpinLock::ScopedLockType sl (lock);
        from->sends.push_back (std::move (ns));
        rebuildBusOrder();
        return true;
    }

    // Salida principal de una pista o de un bus: nullptr = Master, o un bus. Devuelve false si el destino cerraría un lazo
    // (por ejemplo, un bus que sale hacia un bus que ya le envía) o si no es un bus.
    bool setOutput (Track* from, Track* to)
    {
        if (from == nullptr) return false;
        if (to != nullptr)
        {
            if (to == from || ! to->isBus.load()) return false;
            if (from->isBus.load() && reaches (to, from)) return false;
        }
        const SpinLock::ScopedLockType sl (lock);
        from->outputBus = to;
        rebuildBusOrder();
        return true;
    }

    // Cambia el orden de las pistas / buses (arrastrar en la lista). El sonido no cambia: solo el orden en pantalla y al guardar.
    void moveTrack (int from, int to)
    {
        const int n = (int) tracks.size();
        if (! isPositiveAndBelow (from, n) || ! isPositiveAndBelow (to, n) || from == to) return;

        clearUndo();                       // los pasos guardados se refieren al orden anterior
        const SpinLock::ScopedLockType sl (lock);
        auto t = std::move (tracks[(size_t) from]);
        tracks.erase (tracks.begin() + from);
        tracks.insert (tracks.begin() + to, std::move (t));
        rebuildBusOrder();
    }

    void removeSend (Track* from, Track* to)
    {
        const SpinLock::ScopedLockType sl (lock);
        for (size_t k = from->sends.size(); k-- > 0;)
            if (from->sends[k]->target.load() == to)
                from->sends.erase (from->sends.begin() + (long) k);
        rebuildBusOrder();
    }

    // Como en REAPER: manda todas las pistas normales a un bus (los envíos que ya existen no se tocan).
    int sendAllTracksTo (Track* bus)
    {
        int n = 0;
        for (auto& t : tracks)
            if (! t->isBus.load() && t->outputBus.load() != bus && getSend (t.get(), bus) == nullptr)
                if (setSendLevel (t.get(), bus, 1.0f)) ++n;
        return n;
    }

    // ¿Hay camino de envíos de 'a' hasta 'b'? (siguiendo solo buses)
    bool reaches (const Track* a, const Track* b, int depth = 0) const
    {
        if (a == b) return true;
        if (depth > 64) return true;                  // red absurdamente profunda: se trata como lazo
        for (auto& s : a->sends)
            if (auto* nx = s->target.load())
                if (reaches (nx, b, depth + 1)) return true;
        if (a->isBus.load())                           // la salida de un bus a otro bus también es una ruta
            if (auto* nx = a->outputBus.load())
                if (nx != a && reaches (nx, b, depth + 1)) return true;
        return false;
    }

    // Ordena los buses para que cada uno se procese DESPUÉS de todos los que le envían (con el lock tomado).
    void rebuildBusOrder()
    {
        std::vector<Track*> pending, order;
        for (auto& t : tracks)
        {
            t->busRank = -1;
            if (t->isBus.load()) pending.push_back (t.get());
        }

        while (! pending.empty())
        {
            bool progressed = false;
            for (size_t i = 0; i < pending.size();)
            {
                Track* cand = pending[i];
                bool fed = false;
                for (auto* o : pending)
                    if (o != cand)
                    {
                        for (auto& s : o->sends)
                            if (s->target.load() == cand) fed = true;
                        if (o->outputBus.load() == cand) fed = true;       // salida de un bus a este bus
                    }

                if (! fed)
                {
                    order.push_back (cand);
                    pending.erase (pending.begin() + (long) i);
                    progressed = true;
                }
                else ++i;
            }
            if (! progressed) { for (auto* p : pending) order.push_back (p); break; }   // lazo (no debería pasar)
        }

        for (size_t i = 0; i < order.size(); ++i) order[i]->busRank = (int) i;
        busOrder = std::move (order);
    }

    // ------------------------------ Clips ----------------------------------
    std::unique_ptr<Clip> makeClip (const String& name, const File& f, AudioBuffer<float> data, int64 start)
    {
        auto c = std::make_unique<Clip>();
        c->name = name;
        c->file = f;
        c->audio = std::move (data);
        c->startSample = start;
        c->thumb = std::make_unique<AudioThumbnail> (256, formats, thumbCache);
        auto hash = (int64) reinterpret_cast<std::uintptr_t> (c.get());
        c->thumb->setSource (&c->audio, sampleRate, hash);
        return c;
    }

    // Carga el archivo completo en RAM (v0.1). Devuelve nullptr si falla o es muy grande.
    std::unique_ptr<Clip> loadClip (const File& f)
    {
        std::unique_ptr<AudioFormatReader> r (formats.createReaderFor (f));
        if (r == nullptr || r->lengthInSamples <= 0) return nullptr;
        if (r->lengthInSamples * 8 > (int64) 400 * 1024 * 1024) return nullptr;   // tope 400 MB

        const int n = (int) r->lengthInSamples;
        AudioBuffer<float> src (2, n);
        r->read (&src, 0, n, 0, true, true);
        if (r->numChannels == 1)
            src.copyFrom (1, 0, src, 0, 0, n);

        AudioBuffer<float> out;
        if (std::abs (r->sampleRate - sampleRate) > 0.5)
        {
            const double ratio = r->sampleRate / sampleRate;
            const int m = jmax (1, (int) (n / ratio));
            out.setSize (2, m);
            for (int ch = 0; ch < 2; ++ch)
            {
                LagrangeInterpolator li;
                li.process (ratio, src.getReadPointer (ch), out.getWritePointer (ch), m);
            }
        }
        else
        {
            out = std::move (src);
        }
        return makeClip (f.getFileNameWithoutExtension(), f, std::move (out), 0);
    }

    // Copia el tramo [f0, f1) del archivo (posiciones del archivo) a un clip nuevo que empieza en 'start'.
    // 'origin' = posición del archivo donde empieza el buffer de 'src'.
    std::unique_ptr<Clip> makeSub (const Clip& src, int64 origin, int64 f0, int64 f1, int64 start)
    {
        const int n = (int) (f1 - f0);
        AudioBuffer<float> b (2, n);
        for (int ch = 0; ch < 2; ++ch)
            b.copyFrom (ch, 0, src.audio, ch, (int) (f0 - origin), n);
        auto c = makeClip (src.name, src.file, std::move (b), start);
        c->srcOffset = f0;
        return c;
    }

    // Recorta los bordes de un clip: el audio nuevo va de 'newStart' a 'newEnd' (muestras de la línea de tiempo).
    // Se puede volver a alargar: lo que sobra se recupera del archivo original. Devuelve el clip resultante.
    Clip* trimClip (Track& t, Clip* c, int64 newStart, int64 newEnd)
    {
        const int64 s = c->startSample.load();
        const int total = c->audio.getNumSamples();
        const int64 off = c->srcOffset.load();

        int64 f0 = jmax<int64> (0, off + (newStart - s));
        int64 f1 = off + (newEnd - s);

        std::unique_ptr<Clip> full;
        const Clip* srcClip = c;
        int64 origin = off;
        if ((f0 < off || f1 > off + total) && c->file.existsAsFile())
        {
            full = loadClip (c->file);                 // para alargar hay que volver al archivo completo
            if (full != nullptr) { srcClip = full.get(); origin = 0; }
        }

        f0 = jmax (f0, origin);
        f1 = jmin (f1, origin + (int64) srcClip->audio.getNumSamples());
        if (f1 - f0 < 256) return c;
        if (f0 == off && f1 == off + total) return c;

        auto nc = makeSub (*srcClip, origin, f0, f1, s + (f0 - off));
        const int newLen = (int) (f1 - f0);
        nc->fadeInSamples  = f0 == off ? jmin (c->fadeInSamples.load(), newLen) : 0;
        nc->fadeOutSamples = f1 == off + total ? jmin (c->fadeOutSamples.load(), newLen) : 0;
        nc->gain = c->gain.load();
        Clip* result = nc.get();

        std::unique_ptr<Clip> dead;
        {
            const SpinLock::ScopedLockType sl (lock);
            for (size_t i = 0; i < t.clips.size(); ++i)
                if (t.clips[i].get() == c)
                {
                    dead = std::move (t.clips[i]);
                    t.clips[i] = std::move (nc);
                    break;
                }
        }
        retire (std::move (dead));
        return result;
    }

    // ------------------------- Deshacer / Rehacer (Ctrl+Z / Ctrl+Y) -------------------------
    // Cada acción guarda una "foto" del arreglo antes de cambiarlo: qué clips hay en cada pista (con posición y
    // fades) y los puntos de las automatizaciones. Los clips borrados o reemplazados (dividir, recortar) no se
    // destruyen: esperan en el "cementerio" mientras haya un paso de deshacer que los necesite.
    // No cubre: fader/pan/mute/solo, añadir o quitar pistas ni plugins (quitar una pista o un plugin borra el historial).
    // Todo esto corre solo en el hilo de la interfaz.
    struct ClipState  { Clip* clip; int64 start; int fadeIn; int fadeOut; float gain; };
    struct EnvState   { Envelope* env; std::vector<EnvPoint> points; bool active; bool visible; };
    struct TrackState { Track* track; std::vector<ClipState> clips; std::vector<EnvState> envs; };   // track == nullptr = Master
    using Snapshot = std::vector<TrackState>;

    // Empieza una acción deshacible (llamar ANTES de cambiar algo). Si es un gesto con arrastre, termina con undoEnd().
    void undoBegin()
    {
        if (undoSuspend > 0) return;
        pendingRedo = std::move (redoStack);
        redoStack.clear();
        undoStack.push_back (captureState());
        if (undoStack.size() > 100) undoStack.erase (undoStack.begin());
        purgeGraveyard();
    }

    // Fin de un gesto: si no cambió nada (un clic sin mover), se descarta el paso y se conserva el rehacer.
    void undoEnd()
    {
        if (! undoStack.empty() && sameState (undoStack.back(), captureState()))
        {
            undoStack.pop_back();
            if (! pendingRedo.empty()) redoStack = std::move (pendingRedo);
        }
        pendingRedo.clear();
    }

    bool undo()
    {
        if (undoStack.empty() || recording.load()) return false;
        redoStack.push_back (captureState());
        auto s = std::move (undoStack.back());
        undoStack.pop_back();
        applyState (s);
        purgeGraveyard();
        return true;
    }

    bool redo()
    {
        if (redoStack.empty() || recording.load()) return false;
        undoStack.push_back (captureState());
        auto s = std::move (redoStack.back());
        redoStack.pop_back();
        applyState (s);
        purgeGraveyard();
        return true;
    }

    void clearUndo()
    {
        undoStack.clear();
        redoStack.clear();
        pendingRedo.clear();
        graveyard.clear();
    }

    int undoSuspend = 0;   // > 0 mientras se carga un proyecto (no guardar pasos)

private:
    std::vector<Snapshot> undoStack, redoStack, pendingRedo;
    std::vector<std::unique_ptr<Clip>> graveyard;

    static void captureEnvs (std::vector<EnvState>& out, const EnvList& list)
    {
        for (auto& e : list)
            out.push_back ({ e.get(), e->points, e->active.load(), e->visible });
    }

    Snapshot captureState() const
    {
        Snapshot s;
        for (auto& t : tracks)
        {
            TrackState ts;
            ts.track = t.get();
            for (auto& c : t->clips)
                ts.clips.push_back ({ c.get(), c->startSample.load(), c->fadeInSamples.load(), c->fadeOutSamples.load(), c->gain.load() });
            captureEnvs (ts.envs, t->envs);
            s.push_back (std::move (ts));
        }
        TrackState ms;
        ms.track = nullptr;
        captureEnvs (ms.envs, masterEnvs);
        s.push_back (std::move (ms));
        return s;
    }

    static bool sameState (const Snapshot& a, const Snapshot& b)
    {
        if (a.size() != b.size()) return false;
        for (size_t i = 0; i < a.size(); ++i)
        {
            auto& x = a[i];
            auto& y = b[i];
            if (x.track != y.track || x.clips.size() != y.clips.size() || x.envs.size() != y.envs.size()) return false;

            for (size_t k = 0; k < x.clips.size(); ++k)
            {
                auto& p = x.clips[k];
                auto& q = y.clips[k];
                if (p.clip != q.clip || p.start != q.start || p.fadeIn != q.fadeIn || p.fadeOut != q.fadeOut || p.gain != q.gain) return false;
            }
            for (size_t k = 0; k < x.envs.size(); ++k)
            {
                auto& p = x.envs[k];
                auto& q = y.envs[k];
                if (p.env != q.env || p.active != q.active || p.points.size() != q.points.size())
                    return false;
                for (size_t j = 0; j < p.points.size(); ++j)
                    if (p.points[j].sample != q.points[j].sample || p.points[j].value != q.points[j].value) return false;
            }
        }
        return true;
    }

    void applyState (const Snapshot& s)
    {
        const SpinLock::ScopedLockType sl (lock);

        // 1) se sacan los clips de las pistas de la foto; 2) se devuelven en el orden y posición de la foto;
        // 3) los que sobran (no estaban en la foto) van al cementerio
        std::vector<std::unique_ptr<Clip>> pool;
        for (auto& ts : s)
            if (ts.track != nullptr && hasTrack (ts.track))
            {
                for (auto& c : ts.track->clips) pool.push_back (std::move (c));
                ts.track->clips.clear();
            }

        auto takeFrom = [] (std::vector<std::unique_ptr<Clip>>& v, Clip* p) -> std::unique_ptr<Clip>
        {
            for (size_t i = 0; i < v.size(); ++i)
                if (v[i].get() == p)
                {
                    auto r = std::move (v[i]);
                    v.erase (v.begin() + (long) i);
                    return r;
                }
            return nullptr;
        };

        for (auto& ts : s)
        {
            if (ts.track == nullptr || ! hasTrack (ts.track)) continue;
            for (auto& cs : ts.clips)
            {
                auto c = takeFrom (pool, cs.clip);
                if (c == nullptr) c = takeFrom (graveyard, cs.clip);
                for (size_t i = 0; c == nullptr && i < tracks.size(); ++i)      // por si quedó en otra pista
                    c = takeFrom (tracks[i]->clips, cs.clip);
                if (c == nullptr) continue;

                c->startSample = cs.start;
                c->fadeInSamples = cs.fadeIn;
                c->fadeOutSamples = cs.fadeOut;
                c->gain = cs.gain;
                ts.track->clips.push_back (std::move (c));
            }
        }
        for (auto& c : pool) graveyard.push_back (std::move (c));

        auto restoreEnvs = [] (const std::vector<EnvState>& states, EnvList& list)
        {
            for (auto& es : states)
                for (auto& e : list)
                    if (e.get() == es.env)
                    {
                        e->points = es.points;
                        e->active = es.active;               // (visible es solo de pantalla: no se deshace)
                        e->lastApplied = -1.0f;      // fuerza a reenviar el valor al plugin
                        break;
                    }
        };
        for (auto& ts : s)
        {
            if (ts.track == nullptr)            restoreEnvs (ts.envs, masterEnvs);
            else if (hasTrack (ts.track))       restoreEnvs (ts.envs, ts.track->envs);
        }
    }

    // Libera los clips del cementerio que ningún paso de deshacer/rehacer necesita ya
    void purgeGraveyard()
    {
        if (graveyard.empty()) return;

        std::vector<const Clip*> keep;
        for (auto* st : { &undoStack, &redoStack, &pendingRedo })
            for (auto& snap : *st)
                for (auto& ts : snap)
                    for (auto& cs : ts.clips)
                        keep.push_back (cs.clip);

        for (size_t i = graveyard.size(); i-- > 0;)
            if (std::find (keep.begin(), keep.end(), graveyard[i].get()) == keep.end())
                graveyard.erase (graveyard.begin() + (long) i);
    }

    // Un clip que sale de una pista (borrado, dividido, recortado) espera en el cementerio
    void retire (std::unique_ptr<Clip> c)
    {
        if (c == nullptr) return;
        graveyard.push_back (std::move (c));
        purgeGraveyard();
    }

public:
    // ------------------- Exportar un tramo (para trabajarlo en otro DAW) -------------------
    File exportDir() const
    {
        auto d = File::getSpecialLocation (File::userDocumentsDirectory)
                     .getChildFile ("La Pauta Studio").getChildFile ("Exportados");
        d.createDirectory();
        return d;
    }

    // Escribe en un WAV el audio de los clips entre s0 y s1 (muestras de la línea de tiempo).
    // 'only' = una sola pista; nullptr = suma de todas las pistas no silenciadas. Va sin efectos ni fader.
    // Devuelve el archivo, o File() con el motivo en 'err'.
    File exportRange (Track* only, int64 s0, int64 s1, const String& baseName, String& err)
    {
        if (s1 <= s0) { err = String::fromUTF8 ("La selección está vacía"); return {}; }

        auto used = [&] (const Track& t)
        {
            if (t.isBus.load()) return false;
            if (only != nullptr) return &t == only;
            return ! t.mute.load();
        };

        bool any = false;
        for (auto& t : tracks)
            if (used (*t))
                for (auto& c : t->clips)
                    if (c->startSample.load() < s1 && c->startSample.load() + c->audio.getNumSamples() > s0)
                        any = true;
        if (! any) { err = String::fromUTF8 ("No hay audio dentro de la selección"); return {}; }

        auto file = exportDir().getNonexistentChildFile (File::createLegalFileName (baseName) + "_"
                                                          + Time::getCurrentTime().formatted ("%H%M%S"), ".wav");
        std::unique_ptr<FileOutputStream> fos (file.createOutputStream());
        if (fos == nullptr) { err = "No se pudo crear el archivo en " + file.getParentDirectory().getFullPathName(); return {}; }

        WavAudioFormat wav;
        std::unique_ptr<AudioFormatWriter> w (wav.createWriterFor (fos.get(), sampleRate, 2, only != nullptr ? 24 : 32, {}, 0));
        if (w == nullptr) { err = "No se pudo preparar el archivo WAV"; return {}; }
        fos.release();   // el writer es dueño del stream

        constexpr int chunk = 8192;
        AudioBuffer<float> tmp (2, chunk);
        for (int64 p = s0; p < s1; p += chunk)
        {
            const int n = (int) jmin<int64> (chunk, s1 - p);
            tmp.clear();
            for (auto& t : tracks)
                if (used (*t))
                    for (auto& c : t->clips)
                        mixClip (*c, tmp, p, 0, n);
            w->writeFromAudioSampleBuffer (tmp, 0, n);
        }
        w.reset();   // cierra el archivo
        return file;
    }

    // ----------------------------- Exportar la canción ----------------------
    struct ExportSettings
    {
        bool mp3 = false;
        int kbps = 192;                // MP3: 128, 192, 256 o 320
        int bits = 24;                 // WAV: 16 o 24
        int sampleRate = 44100;        // 44100 o 48000
        bool stems = false;            // false = mezcla del Master; true = un archivo por pista (con sus FX y su fader)
        bool useSelection = false;     // false = toda la canción; true = la selección de tiempo
        File folder;
        String baseName { "Mezcla" };
    };

    // Primera muestra y última (sin incluir) que se exportarían. Devuelve false si no hay nada que exportar.
    bool exportBounds (const ExportSettings& st, int64& a, int64& b) const
    {
        if (st.useSelection)
        {
            a = selStart.load();
            b = selEnd.load();
            return b > a;
        }

        int64 end = 0;
        const double spb = samplesPerBeat();
        for (auto& t : tracks)
        {
            for (auto& c : t->clips)
                end = jmax (end, c->startSample.load() + (int64) c->audio.getNumSamples());
            for (auto& mi : t->midiItems)
                end = jmax (end, mi->startSample.load() + (int64) (mi->lenBeats.load() * spb));
        }
        a = 0;
        b = end + (int64) (2.0 * sampleRate);       // 2 s de cola para reverbs y delays
        return end > 0;
    }

    // Render offline: pasa la canción por exactamente la misma cadena que al reproducir (plugins, bypass, automatización,
    // fader/pan, envíos, buses, Master). 'progress' recibe 0..1 y devuelve false para cancelar.
    // Se llama desde un hilo aparte; durante el render el audio en vivo queda en silencio.
    bool renderExport (const ExportSettings& st, const std::function<bool (double)>& progress, StringArray& outFiles, String& err)
    {
        int64 s0 = 0, s1 = 0;
        if (! exportBounds (st, s0, s1))
        {
            err = st.useSelection ? String (String::fromUTF8 ("La selección de tiempo está vacía")) : String ("No hay audio en el proyecto para exportar");
            return false;
        }
        if (! st.folder.isDirectory() && ! st.folder.createDirectory().wasOk())
        {
            err = "No se pudo crear la carpeta de destino";
            return false;
        }

        struct Guard
        {
            Engine& e;
            explicit Guard (Engine& x) : e (x)
            {
                e.rendering = true;
                const SpinLock::ScopedLockType sl (e.lock);       // espera a que termine el bloque de audio en curso
            }
            ~Guard() { e.tap = nullptr; e.rendering = false; }
        } guard (*this);

        const double outRate = (double) st.sampleRate;
        const bool resample = std::abs (outRate - sampleRate) > 0.5;
        const int chunk = jmin (maxBlock, 1024);

        std::vector<std::unique_ptr<ExportSink>> sinks;
        const String ext = st.mp3 ? ".mp3" : ".wav";
        const String base = File::createLegalFileName (st.baseName.isEmpty() ? String ("Mezcla") : st.baseName);

        auto openSink = [&] (Track* tr, const File& file) -> bool
        {
            auto sk = std::make_unique<ExportSink>();
            sk->track = tr;
            sk->file = file;
            if (resample) sk->rs.init (sampleRate, outRate);

            if (st.mp3)
            {
                char eb[256] = {};
                sk->mp3 = lpMp3Open (file.getFullPathName().toWideCharPointer(), st.sampleRate, st.kbps, eb, 256);
                if (sk->mp3 == nullptr) { err = String::fromUTF8 (eb); return false; }
            }
            else
            {
                std::unique_ptr<FileOutputStream> fos (file.createOutputStream());
                if (fos == nullptr) { err = "No se pudo crear el archivo:\n" + file.getFullPathName(); return false; }
                WavAudioFormat wav;
                sk->wav.reset (wav.createWriterFor (fos.get(), outRate, 2, st.bits, {}, 0));
                if (sk->wav == nullptr) { err = "No se pudo preparar el archivo WAV"; return false; }
                fos.release();    // el writer es dueño del stream
            }
            sinks.push_back (std::move (sk));
            return true;
        };

        if (! st.stems)
        {
            if (! openSink (nullptr, st.folder.getNonexistentChildFile (base, ext))) return false;
        }
        else
        {
            for (auto& t : tracks)
            {
                bool hasAudio = t->isBus.load();
                for (auto& c : t->clips)
                    if (c->startSample.load() < s1 && c->startSample.load() + c->audio.getNumSamples() > s0) hasAudio = true;
                for (auto& mi : t->midiItems)
                    if (mi->startSample.load() < s1 && mi->startSample.load() + (int64) (mi->lenBeats.load() * samplesPerBeat()) > s0) hasAudio = true;
                if (! hasAudio) continue;

                const String nm = base + "_" + File::createLegalFileName (t->name);
                if (! openSink (t.get(), st.folder.getNonexistentChildFile (nm, ext))) { abortSinks (sinks); return false; }
            }
            if (sinks.empty()) { err = "No hay pistas con audio para exportar"; return false; }
        }

        RenderTap rt;
        for (auto& sk : sinks)
            if (sk->track != nullptr)
                rt.stems.push_back ({ sk->track, AudioBuffer<float> (2, chunk) });
        {
            size_t k = 0;
            for (auto& sk : sinks)
                if (sk->track != nullptr) sk->stem = &rt.stems[k++];
        }
        tap = &rt;

        // estado limpio: sin colas de reverb o delay de la reproducción anterior
        for (auto& p : masterPlugins) p->reset();
        for (auto& t : tracks)
        {
            for (auto& p : t->plugins) p->reset();
            t->lastGL = t->lastGR = -1.0f;
        }
        lastMasterG = -1.0f;

        bool cancelled = false, failed = false;
        const double total = (double) (s1 - s0);

        for (int64 pos = s0; pos < s1 && ! failed; pos += chunk)
        {
            const int n = (int) jmin<int64> (chunk, s1 - pos);
            mix.clear (0, n);
            processMix (pos, n, true, false, false, n, 0, nullptr, 0);

            for (auto& sk : sinks)
            {
                const float* l = sk->stem != nullptr ? sk->stem->buf.getReadPointer (0) : mix.getReadPointer (0);
                const float* r = sk->stem != nullptr ? sk->stem->buf.getReadPointer (1) : mix.getReadPointer (1);
                if (! deliver (*sk, l, r, n, st, err)) { failed = true; break; }
            }

            if (! progress ((double) (pos - s0 + n) / total)) { cancelled = true; break; }
        }

        if (! failed && ! cancelled)
            for (auto& sk : sinks)
                if (resample && ! finishResample (*sk, st, err)) { failed = true; break; }

        // cerrar archivos
        for (auto& sk : sinks)
        {
            sk->wav.reset();
            if (sk->mp3 != nullptr)
            {
                char eb[256] = {};
                if (! lpMp3Close (sk->mp3, eb, 256) && ! failed && ! cancelled) { failed = true; err = String::fromUTF8 (eb); }
                sk->mp3 = nullptr;
            }
        }

        // dejar el motor como estaba
        for (auto& p : masterPlugins) p->reset();
        for (auto& t : tracks)
        {
            for (auto& p : t->plugins) p->reset();
            t->lastGL = t->lastGR = -1.0f;
        }
        lastMasterG = -1.0f;

        if (failed || cancelled)
        {
            for (auto& sk : sinks) sk->file.deleteFile();
            if (cancelled && ! failed) err = String::fromUTF8 ("Exportación cancelada");
            return false;
        }

        for (auto& sk : sinks) outFiles.add (sk->file.getFullPathName());
        return true;
    }

    // Pasa el audio de un clip por los efectos de su pista (afinador, etc.) en modo offline y deja el resultado en 'out'.
    // Compensa la latencia de los plugins. Se llama desde un hilo aparte; durante el proceso el audio en vivo se detiene.
    bool renderClipThroughFx (Track& t, Clip* c, AudioBuffer<float>& out, const std::function<bool (double)>& progress, String& err)
    {
        int active = 0;
        for (auto& p : t.plugins) if (! isOff (t.fxOff, p.get())) ++active;
        if (active == 0)
        {
            err = String::fromUTF8 ("Esta pista no tiene efectos encendidos para aplicar");
            return false;
        }

        struct Guard
        {
            Engine& e;
            explicit Guard (Engine& x) : e (x)
            {
                e.rendering = true;
                const SpinLock::ScopedLockType sl (e.lock);
            }
            ~Guard() { e.rendering = false; }
        } guard (*this);

        int lat = 0;
        for (auto& p : t.plugins) if (! isOff (t.fxOff, p.get())) lat += jmax (0, p->getLatencySamples());

        const int n = c->audio.getNumSamples();
        const int64 start = c->startSample.load();
        const int chunk = jmin (maxBlock, 1024);
        const int total = n + lat;
        out.setSize (2, n);
        out.clear();

        for (auto& p : t.plugins) p->reset();
        AudioBuffer<float> work (8, chunk);
        bool cancelled = false;

        for (int pos = 0; pos < total; pos += chunk)
        {
            const int m = jmin (chunk, total - pos);
            work.clear();
            const int avail = jmax (0, jmin (m, n - pos));
            if (avail > 0)
                for (int ch = 0; ch < 2; ++ch)
                    work.copyFrom (ch, 0, c->audio, ch, pos, avail);

            blockPos = start + pos;                // los afinadores ven la posición real del clip en el proyecto
            blockPlaying = true;
            blockRec = false;

            for (auto& p : t.plugins)
                processPlugin (*p, work, m, isOff (t.fxOff, p.get()));

            for (int i = 0; i < m; ++i)
            {
                const int o = pos + i - lat;
                if (o >= 0 && o < n)
                    for (int ch = 0; ch < 2; ++ch)
                        out.setSample (ch, o, work.getSample (ch, i));
            }
            if (! progress ((double) (pos + m) / (double) total)) { cancelled = true; break; }
        }

        for (auto& p : t.plugins) p->reset();
        if (cancelled) { err = String::fromUTF8 ("Cancelado"); return false; }
        return true;
    }

    // Escribe el audio crudo de un clip como WAV (para arrastrarlo a un afinador u otro programa). Devuelve el archivo o File() si falla.
    File writeClipForExternal (const Clip& c)
    {
        auto dir = File::getSpecialLocation (File::userDocumentsDirectory)
                       .getChildFile ("La Pauta Studio").getChildFile ("Para afinar");
        dir.createDirectory();
        const File f = dir.getNonexistentChildFile (File::createLegalFileName (c.name), ".wav");
        std::unique_ptr<FileOutputStream> fos (f.createOutputStream());
        if (fos == nullptr) return {};
        WavAudioFormat wav;
        std::unique_ptr<AudioFormatWriter> w (wav.createWriterFor (fos.get(), sampleRate, 2, 24, {}, 0));
        if (w == nullptr) return {};
        fos.release();
        w->writeFromAudioSampleBuffer (c.audio, 0, c.audio.getNumSamples());
        return f;
    }

    // Reemplaza un clip por el audio de un archivo (mismo lugar, mismo volumen). Un solo paso de Ctrl+Z lo devuelve.
    Clip* replaceClipWithFile (Track& t, Clip* old, const File& f)
    {
        auto nc = loadClip (f);
        if (nc == nullptr) return nullptr;
        nc->startSample = old->startSample.load();
        nc->gain = old->gain.load();
        const int len = nc->audio.getNumSamples();
        nc->fadeInSamples = jmin (len, old->fadeInSamples.load());
        nc->fadeOutSamples = jmin (len, old->fadeOutSamples.load());
        Clip* result = nc.get();

        undoBegin();
        std::unique_ptr<Clip> dead;
        {
            const SpinLock::ScopedLockType sl (lock);
            for (size_t i = 0; i < t.clips.size(); ++i)
                if (t.clips[i].get() == old)
                {
                    dead = std::move (t.clips[i]);
                    t.clips.erase (t.clips.begin() + (long) i);
                    break;
                }
            t.clips.push_back (std::move (nc));
        }
        retire (std::move (dead));
        return result;
    }

    // Guarda 'audio' como WAV y cambia el clip viejo por uno nuevo en el mismo lugar (con sus fades y volumen).
    // Un solo paso de Ctrl+Z devuelve el original. Debe llamarse desde el hilo principal.
    Clip* replaceClipWithAudio (Track& t, Clip* old, AudioBuffer<float>&& audio, String& err)
    {
        auto dir = File::getSpecialLocation (File::userDocumentsDirectory)
                       .getChildFile ("La Pauta Studio").getChildFile ("Procesados");
        dir.createDirectory();
        const File f = dir.getNonexistentChildFile (File::createLegalFileName (old->name) + "_procesado", ".wav");

        {
            std::unique_ptr<FileOutputStream> fos (f.createOutputStream());
            if (fos == nullptr) { err = "No se pudo crear el archivo:\n" + f.getFullPathName(); return nullptr; }
            WavAudioFormat wav;
            std::unique_ptr<AudioFormatWriter> w (wav.createWriterFor (fos.get(), sampleRate, 2, 24, {}, 0));
            if (w == nullptr) { err = "No se pudo preparar el archivo WAV"; return nullptr; }
            fos.release();
            w->writeFromAudioSampleBuffer (audio, 0, audio.getNumSamples());
        }

        auto nc = makeClip (old->name, f, std::move (audio), old->startSample.load());
        nc->fadeInSamples = old->fadeInSamples.load();
        nc->fadeOutSamples = old->fadeOutSamples.load();
        nc->gain = old->gain.load();
        Clip* result = nc.get();

        undoBegin();
        std::unique_ptr<Clip> dead;
        {
            const SpinLock::ScopedLockType sl (lock);
            for (size_t i = 0; i < t.clips.size(); ++i)
                if (t.clips[i].get() == old)
                {
                    dead = std::move (t.clips[i]);
                    t.clips.erase (t.clips.begin() + (long) i);
                    break;
                }
            t.clips.push_back (std::move (nc));
        }
        retire (std::move (dead));
        return result;
    }

    // Copia de un clip (mismo audio, fades y tramo del archivo) que empieza en 'newStart'. Devuelve la copia.
    // recordUndo = true: la copia es un paso de Ctrl+Z (el gesto del ratón lo abre él mismo con undoBegin).
    Clip* duplicateClip (Track& t, Clip* c, int64 newStart, bool recordUndo)
    {
        if (recordUndo) undoBegin();

        AudioBuffer<float> b (c->audio);                 // copia del audio
        auto nc = makeClip (c->name, c->file, std::move (b), jmax<int64> (0, newStart));
        nc->srcOffset = c->srcOffset.load();
        nc->fadeInSamples = c->fadeInSamples.load();
        nc->fadeOutSamples = c->fadeOutSamples.load();
        nc->gain = c->gain.load();
        Clip* result = nc.get();

        const SpinLock::ScopedLockType sl (lock);
        t.clips.push_back (std::move (nc));
        return result;
    }

    // Tras cancelar una copia con undo(): se recupera el rehacer que había antes del gesto
    void dropRedo() { redoStack = std::move (pendingRedo); pendingRedo.clear(); }

    // Pasa un clip de una pista a otra (misma posición en el tiempo)
    void moveClip (Track& from, Track& to, Clip* c)
    {
        if (&from == &to) return;
        const SpinLock::ScopedLockType sl (lock);
        for (size_t i = 0; i < from.clips.size(); ++i)
            if (from.clips[i].get() == c)
            {
                to.clips.push_back (std::move (from.clips[i]));
                from.clips.erase (from.clips.begin() + (long) i);
                return;
            }
    }

    void addClip (Track& t, std::unique_ptr<Clip> c)
    {
        undoBegin();
        const SpinLock::ScopedLockType sl (lock);
        t.clips.push_back (std::move (c));
    }

    void removeClip (Track& t, Clip* c)
    {
        undoBegin();
        std::unique_ptr<Clip> dead;
        {
            const SpinLock::ScopedLockType sl (lock);
            for (size_t i = 0; i < t.clips.size(); ++i)
                if (t.clips[i].get() == c)
                {
                    dead = std::move (t.clips[i]);
                    t.clips.erase (t.clips.begin() + (long) i);
                    break;
                }
        }
        retire (std::move (dead));
    }

    void splitClip (Track& t, Clip* c, int64 at)
    {
        const int64 s = c->startSample.load();
        const int64 rel = at - s;
        const int total = c->audio.getNumSamples();
        if (rel <= 0 || rel >= total) return;
        undoBegin();

        AudioBuffer<float> a (2, (int) rel), b (2, total - (int) rel);
        for (int ch = 0; ch < 2; ++ch)
        {
            a.copyFrom (ch, 0, c->audio, ch, 0, (int) rel);
            b.copyFrom (ch, 0, c->audio, ch, (int) rel, total - (int) rel);
        }
        auto ca = makeClip (c->name, c->file, std::move (a), s);
        auto cb = makeClip (c->name, c->file, std::move (b), at);
        ca->srcOffset = c->srcOffset.load();
        cb->srcOffset = c->srcOffset.load() + rel;
        ca->fadeInSamples = jmin (c->fadeInSamples.load(), (int) rel);                       // cada mitad conserva su borde
        cb->fadeOutSamples = jmin (c->fadeOutSamples.load(), total - (int) rel);
        ca->gain = c->gain.load();                                                           // las dos mitades conservan el volumen
        cb->gain = c->gain.load();

        std::unique_ptr<Clip> dead;
        {
            const SpinLock::ScopedLockType sl (lock);
            for (size_t i = 0; i < t.clips.size(); ++i)
                if (t.clips[i].get() == c)
                {
                    dead = std::move (t.clips[i]);
                    t.clips.erase (t.clips.begin() + (long) i);
                    break;
                }
            t.clips.push_back (std::move (ca));
            t.clips.push_back (std::move (cb));
        }
        retire (std::move (dead));
    }

    // ----------------------------- Plugins ---------------------------------
    void addPlugin (Track& t, std::unique_ptr<AudioPluginInstance> p)
    {
        p->setRateAndBufferSizeDetails (sampleRate, maxBlock);
        p->prepareToPlay (sampleRate, maxBlock);
        p->setPlayHead (this);       // los plugins (afinadores, etc.) leen play/posición/BPM del DAW
        const SpinLock::ScopedLockType sl (lock);
        t.plugins.push_back (std::move (p));
    }

    void removePlugin (Track& t, int index)
    {
        clearUndo();      // quitar un plugin borra sus automatizaciones
        std::unique_ptr<AudioPluginInstance> dead;
        {
            const SpinLock::ScopedLockType sl (lock);
            if (! isPositiveAndBelow (index, (int) t.plugins.size())) return;
            dropEnvelopesOf (t.envs, t.plugins[(size_t) index].get());
            t.fxOff.erase (std::remove (t.fxOff.begin(), t.fxOff.end(), t.plugins[(size_t) index].get()), t.fxOff.end());
            dead = std::move (t.plugins[(size_t) index]);
            t.plugins.erase (t.plugins.begin() + index);
        }
        dead->releaseResources();
    }

    // ------------------------ Input FX (efectos de entrada) -----------------
    void addInputPlugin (Track& t, std::unique_ptr<AudioPluginInstance> p)
    {
        p->setRateAndBufferSizeDetails (sampleRate, maxBlock);
        p->prepareToPlay (sampleRate, maxBlock);
        p->setPlayHead (this);       // los plugins (afinadores, etc.) leen play/posición/BPM del DAW
        const SpinLock::ScopedLockType sl (lock);
        t.inputPlugins.push_back (std::move (p));
    }

    void removeInputPlugin (Track& t, int index)
    {
        std::unique_ptr<AudioPluginInstance> dead;
        {
            const SpinLock::ScopedLockType sl (lock);
            if (! isPositiveAndBelow (index, (int) t.inputPlugins.size())) return;
            dead = std::move (t.inputPlugins[(size_t) index]);
            t.inputPlugins.erase (t.inputPlugins.begin() + index);
        }
        dead->releaseResources();
    }

    // ------------------------ Plugins del canal Master ----------------------
    void addMasterPlugin (std::unique_ptr<AudioPluginInstance> p)
    {
        p->setRateAndBufferSizeDetails (sampleRate, maxBlock);
        p->prepareToPlay (sampleRate, maxBlock);
        p->setPlayHead (this);       // los plugins (afinadores, etc.) leen play/posición/BPM del DAW
        const SpinLock::ScopedLockType sl (lock);
        masterPlugins.push_back (std::move (p));
    }

    void removeMasterPlugin (int index)
    {
        clearUndo();
        std::unique_ptr<AudioPluginInstance> dead;
        {
            const SpinLock::ScopedLockType sl (lock);
            if (! isPositiveAndBelow (index, (int) masterPlugins.size())) return;
            dropEnvelopesOf (masterEnvs, masterPlugins[(size_t) index].get());
            masterFxOff.erase (std::remove (masterFxOff.begin(), masterFxOff.end(), masterPlugins[(size_t) index].get()), masterFxOff.end());
            dead = std::move (masterPlugins[(size_t) index]);
            masterPlugins.erase (masterPlugins.begin() + index);
        }
        dead->releaseResources();
    }

    // ------------------------ Cadena de FX: bypass, orden y reemplazo --------
    // 't' = nullptr significa el canal Master. El plugin de arriba procesa primero.
    std::vector<AudioPluginInstance*>& fxOffOf (Track* t) { return t != nullptr ? t->fxOff : masterFxOff; }

    static bool isOff (const std::vector<AudioPluginInstance*>& v, const AudioPluginInstance* p)
    {
        return std::find (v.begin(), v.end(), p) != v.end();
    }

    bool isFxOff (Track* t, AudioPluginInstance* p) { return isOff (fxOffOf (t), p); }

    void setFxOff (Track* t, AudioPluginInstance* p, bool off)
    {
        const SpinLock::ScopedLockType sl (lock);
        auto& v = fxOffOf (t);
        v.erase (std::remove (v.begin(), v.end(), p), v.end());
        if (off) v.push_back (p);
    }

    // true si hay efectos y todos están apagados
    bool allFxOff (Track* t)
    {
        auto& list = pluginsOf (t);
        if (list.empty()) return false;
        for (auto& p : list)
            if (! isFxOff (t, p.get())) return false;
        return true;
    }

    // Bypass All: apaga (o enciende) todos los efectos de la pista / del Master a la vez
    void setAllFxOff (Track* t, bool off)
    {
        const SpinLock::ScopedLockType sl (lock);
        auto& v = fxOffOf (t);
        v.clear();
        if (off)
            for (auto& p : pluginsOf (t)) v.push_back (p.get());
    }

    // Cambia el orden de la cadena (el plugin conserva su bypass y sus automatizaciones)
    void movePlugin (Track* t, int from, int to)
    {
        const SpinLock::ScopedLockType sl (lock);
        auto& list = pluginsOf (t);
        const int n = (int) list.size();
        if (! isPositiveAndBelow (from, n) || ! isPositiveAndBelow (to, n) || from == to) return;

        auto p = std::move (list[(size_t) from]);
        list.erase (list.begin() + from);
        list.insert (list.begin() + to, std::move (p));
    }

    // Reemplaza el plugin de la posición 'index' por otro: mismo lugar y mismo bypass; los demás no se tocan.
    // Las automatizaciones del plugin viejo se borran (sus parámetros ya no existen). Devuelve el plugin nuevo.
    AudioPluginInstance* replacePlugin (Track* t, int index, std::unique_ptr<AudioPluginInstance> np)
    {
        if (np == nullptr) return nullptr;
        clearUndo();
        np->setRateAndBufferSizeDetails (sampleRate, maxBlock);
        np->prepareToPlay (sampleRate, maxBlock);
        np->setPlayHead (this);       // los plugins (afinadores, etc.) leen play/posición/BPM del DAW

        std::unique_ptr<AudioPluginInstance> dead;
        AudioPluginInstance* result = nullptr;
        {
            const SpinLock::ScopedLockType sl (lock);
            auto& list = pluginsOf (t);
            if (! isPositiveAndBelow (index, (int) list.size())) return nullptr;

            auto& off = fxOffOf (t);
            AudioPluginInstance* old = list[(size_t) index].get();
            const bool wasOff = isOff (off, old);
            dropEnvelopesOf (envsOf (t), old);
            off.erase (std::remove (off.begin(), off.end(), old), off.end());

            result = np.get();
            dead = std::move (list[(size_t) index]);
            list[(size_t) index] = std::move (np);
            if (wasOff) off.push_back (result);
        }
        dead->releaseResources();
        return result;
    }

    // ------------------------------ Automatización --------------------------
    // 't' = nullptr significa el canal Master.
    EnvList& envsOf (Track* t)       { return t != nullptr ? t->envs : masterEnvs; }
    PluginList& pluginsOf (Track* t) { return t != nullptr ? t->plugins : masterPlugins; }

    static String envDisplayName (int target, AudioPluginInstance* plugin, AudioProcessorParameter* param)
    {
        const String fx = plugin != nullptr ? plugin->getName() : String ("FX");
        switch (target)
        {
            case envVolume: return "Volumen";
            case envPan:    return "Pan";
            case envMute:   return "Mute";
            case envBypass: return fx + " > Bypass";
            default:        return fx + " > " + (param != nullptr ? param->getName (40) : String ("?"));
        }
    }

    Envelope* findEnvelope (EnvList& list, int target, AudioPluginInstance* plugin, int paramIndex)
    {
        for (auto& e : list)
            if (e->target == target && e->plugin == plugin && e->paramIndex == paramIndex)
                return e.get();
        return nullptr;
    }

    // Devuelve la envolvente pedida; si no existe la crea (vacía). Puede devolver nullptr si el parámetro no existe.
    Envelope* getOrCreateEnvelope (EnvList& list, int target, AudioPluginInstance* plugin, int paramIndex)
    {
        if (auto* found = findEnvelope (list, target, plugin, paramIndex))
            return found;

        auto e = std::make_unique<Envelope>();
        e->target = target;
        e->plugin = plugin;
        e->paramIndex = paramIndex;

        if (target == envParam)
        {
            if (plugin == nullptr) return nullptr;
            auto& ps = plugin->getParameters();
            if (! isPositiveAndBelow (paramIndex, ps.size())) return nullptr;
            e->param = ps[paramIndex];
        }
        e->name = envDisplayName (target, plugin, e->param);

        auto* raw = e.get();
        const SpinLock::ScopedLockType sl (lock);
        list.push_back (std::move (e));
        return raw;
    }

    // Edición de puntos (siempre desde el hilo de la interfaz)
    void envAddPoint (Envelope& e, int64 s, float v)
    {
        s = jmax<int64> (0, s);
        v = jlimit (0.0f, 1.0f, v);

        const SpinLock::ScopedLockType sl (lock);
        size_t i = 0;
        while (i < e.points.size() && e.points[i].sample < s) ++i;

        if (i < e.points.size() && e.points[i].sample == s)
            e.points[i].value = v;
        else
            e.points.insert (e.points.begin() + (long) i, EnvPoint { s, v });
    }

    // Mueve un punto sin saltarse a sus vecinos (así la lista siempre queda ordenada)
    void envSetPoint (Envelope& e, int idx, int64 s, float v)
    {
        const SpinLock::ScopedLockType sl (lock);
        if (! isPositiveAndBelow (idx, (int) e.points.size())) return;

        const int64 lo = idx > 0 ? e.points[(size_t) idx - 1].sample + 1 : 0;
        const int64 hi = idx + 1 < (int) e.points.size() ? e.points[(size_t) idx + 1].sample - 1
                                                          : std::numeric_limits<int64>::max();
        e.points[(size_t) idx] = EnvPoint { jlimit (lo, jmax (lo, hi), s), jlimit (0.0f, 1.0f, v) };
    }

    void envRemovePoint (Envelope& e, int idx)
    {
        const SpinLock::ScopedLockType sl (lock);
        if (isPositiveAndBelow (idx, (int) e.points.size()))
            e.points.erase (e.points.begin() + idx);
    }

    void envClear (Envelope& e)
    {
        const SpinLock::ScopedLockType sl (lock);
        e.points.clear();
    }

    // Se llama con 'lock' tomado: quita las envolventes que apuntan a un plugin que se va a destruir
    static void dropEnvelopesOf (EnvList& list, AudioPluginInstance* p)
    {
        list.erase (std::remove_if (list.begin(), list.end(),
                                    [p] (const std::unique_ptr<Envelope>& e) { return e->plugin == p; }),
                    list.end());
    }

    // ----------------------------- Transporte ------------------------------
    // Posición de inicio: el punto donde el usuario puso el cursor estando detenido. Al parar (o al llegar
    // al final) el cursor siempre vuelve aquí.
    void play()
    {
        if (playing.load()) return;
        position = startPos.load();
        playing = true;
    }

    // El usuario mueve el cursor. Si está detenido, ese punto pasa a ser la nueva posición de inicio;
    // si está sonando, solo salta (la posición de inicio no cambia).
    void setCursor (int64 s)
    {
        s = jmax<int64> (0, s);
        position = s;
        if (! playing.load())
            startPos = s;
    }

    // Detiene y devuelve el cursor a la posición de inicio. Devuelve true si se grabó algo (para refrescar la UI).
    bool stop()
    {
        playing = false;
        const bool recorded = recording.load() ? stopRecording() : false;
        position = startPos.load();
        return recorded;
    }

    bool anyArmed() const
    {
        for (auto& t : tracks) if (t->armed) return true;
        return false;
    }

    bool startRecording()
    {
        if (! anyArmed()) return false;

        auto dir = File::getSpecialLocation (File::userDocumentsDirectory)
                       .getChildFile ("La Pauta Studio").getChildFile ("Grabaciones");
        dir.createDirectory();

        recStart = position.load();
        WavAudioFormat wav;

        for (auto& t : tracks)
        {
            if (! t->armed) continue;

            auto file = dir.getNonexistentChildFile (t->name + "_" + Time::getCurrentTime().formatted ("%H%M%S"), ".wav");
            std::unique_ptr<FileOutputStream> fos (file.createOutputStream());
            if (fos == nullptr) continue;

            std::unique_ptr<AudioFormatWriter> w (wav.createWriterFor (fos.get(), sampleRate, 1, 24, {}, 0));
            if (w == nullptr) continue;
            fos.release();   // el writer es dueño del stream

            auto tw = std::make_unique<AudioFormatWriter::ThreadedWriter> (w.release(), writerThread, 32768);
            t->recFile = file;
            const SpinLock::ScopedLockType sl (lock);
            t->writer = std::move (tw);
        }

        recording = true;
        playing = true;
        return true;
    }

    bool stopRecording()
    {
        recording = false;

        std::vector<std::pair<Track*, std::unique_ptr<AudioFormatWriter::ThreadedWriter>>> done;
        {
            const SpinLock::ScopedLockType sl (lock);
            for (auto& t : tracks)
                if (t->writer != nullptr)
                    done.push_back ({ t.get(), std::move (t->writer) });
        }

        int64 latency = 0;
        if (auto* d = deviceManager.getCurrentAudioDevice())
            latency = d->getInputLatencyInSamples() + d->getOutputLatencyInSamples();

        bool any = false;
        for (auto& p : done)
        {
            p.second.reset();   // vacía y cierra el archivo
            if (auto clip = loadClip (p.first->recFile))
            {
                int64 fxLat = 0;                                           // latencia de los Input FX (lookahead, etc.)
                for (auto& ip : p.first->inputPlugins) fxLat += ip->getLatencySamples();
                clip->startSample = jmax<int64> (0, recStart - latency - fxLat);   // compensa latencia
                addClip (*p.first, std::move (clip));
                any = true;
            }
        }
        return any;
    }

    // ----------------------------- Proyecto --------------------------------
    bool saveProject (const File& f)
    {
        XmlElement root ("LAPAUTA_PROJECT");
        root.setAttribute ("master", (double) masterGain.load());
        root.setAttribute ("bpm", bpm.load());
        root.setAttribute ("grid", gridId);
        root.setAttribute ("loopOn", loopOn.load());
        root.setAttribute ("loopStart", String (loopStart.load()));
        root.setAttribute ("loopEnd", String (loopEnd.load()));

        for (auto& t : tracks)
        {
            auto* te = root.createNewChildElement ("TRACK");
            te->setAttribute ("name", t->name);
            te->setAttribute ("height", t->uiHeight.load());
            te->setAttribute ("color", String (t->color.load()));
            te->setAttribute ("gain", (double) t->gain.load());
            te->setAttribute ("pan", (double) t->pan.load());
            te->setAttribute ("mute", t->mute.load());
            te->setAttribute ("solo", t->solo.load());
            te->setAttribute ("armed", t->armed.load());
            te->setAttribute ("input", t->inputChannel.load());
            te->setAttribute ("monitor", t->monitor.load());
            te->setAttribute ("bus", t->isBus.load());
            if (t->isMidi.load())
            {
                te->setAttribute ("midi", true);
                te->setAttribute ("scaleRoot", t->scaleRoot.load());
                te->setAttribute ("scaleType", t->scaleType.load());
                te->setAttribute ("scaleLock", t->scaleLock.load());

                for (auto& mi : t->midiItems)
                {
                    auto* me = te->createNewChildElement ("MIDIITEM");
                    me->setAttribute ("name", mi->name);
                    me->setAttribute ("start", String (mi->startSample.load()));
                    me->setAttribute ("beats", mi->lenBeats.load());
                    for (auto& nt : mi->notes)
                    {
                        auto* ne = me->createNewChildElement ("N");
                        ne->setAttribute ("s", nt.start);
                        ne->setAttribute ("l", nt.len);
                        ne->setAttribute ("n", nt.note);
                        ne->setAttribute ("v", nt.vel);
                    }
                }

                auto* se = te->createNewChildElement ("SAMPLER");
                se->setAttribute ("root", t->sampler.rootNote);
                if (t->sampler.keySound != nullptr) se->setAttribute ("key", t->sampler.keySound->file.getFullPathName());
                for (auto& kv : t->sampler.pads)
                    if (kv.second != nullptr)
                    {
                        auto* pe = se->createNewChildElement ("PAD");
                        pe->setAttribute ("note", kv.first);
                        pe->setAttribute ("file", kv.second->file.getFullPathName());
                    }
            }
            te->setAttribute ("out", indexOf (t->outputBus.load()));
            for (auto& sd : t->sends)
            {
                auto* se = te->createNewChildElement ("SEND");
                se->setAttribute ("to", indexOf (sd->target.load()));
                se->setAttribute ("level", (double) sd->level.load());
                se->setAttribute ("pan", (double) sd->pan.load());
                se->setAttribute ("mute", sd->mute.load());
            }

            for (auto& c : t->clips)
            {
                auto* ce = te->createNewChildElement ("CLIP");
                ce->setAttribute ("file", c->file.getFullPathName());
                ce->setAttribute ("start", String (c->startSample.load()));
                ce->setAttribute ("offset", String (c->srcOffset.load()));
                ce->setAttribute ("len", c->audio.getNumSamples());
                ce->setAttribute ("fadein", c->fadeInSamples.load());
                ce->setAttribute ("fadeout", c->fadeOutSamples.load());
                ce->setAttribute ("gain", (double) c->gain.load());
                if (c->fx != nullptr)
                    for (auto& p : c->fx->plugins)
                    {
                        auto* fx = ce->createNewChildElement ("FX");
                        fx->setAttribute ("bypass", isOff (c->fx->fxOff, p.get()));
                        if (auto desc = p->getPluginDescription().createXml())
                            fx->addChildElement (desc.release());
                        MemoryBlock mb;
                        p->getStateInformation (mb);
                        fx->setAttribute ("state", mb.toBase64Encoding());
                    }
            }

            for (auto& p : t->plugins)
            {
                auto* fx = te->createNewChildElement ("FX");
                fx->setAttribute ("bypass", isOff (t->fxOff, p.get()));
                if (auto desc = p->getPluginDescription().createXml())
                    fx->addChildElement (desc.release());
                MemoryBlock mb;
                p->getStateInformation (mb);
                fx->setAttribute ("state", mb.toBase64Encoding());
            }

            saveEnvelopes (*te, t->envs, t->plugins);

            if (! t->inputPlugins.empty())
            {
                auto* ie = te->createNewChildElement ("INPUTFX");
                for (auto& p : t->inputPlugins)
                {
                    auto* fx = ie->createNewChildElement ("FX");
                    if (auto desc = p->getPluginDescription().createXml())
                        fx->addChildElement (desc.release());
                    MemoryBlock mb;
                    p->getStateInformation (mb);
                    fx->setAttribute ("state", mb.toBase64Encoding());
                }
            }
        }

        auto* menv = root.createNewChildElement ("MASTERENV");
        saveEnvelopes (*menv, masterEnvs, masterPlugins);

        auto* mfx = root.createNewChildElement ("MASTERFX");
        for (auto& p : masterPlugins)
        {
            auto* fx = mfx->createNewChildElement ("FX");
            fx->setAttribute ("bypass", isOff (masterFxOff, p.get()));
            if (auto desc = p->getPluginDescription().createXml())
                fx->addChildElement (desc.release());
            MemoryBlock mb;
            p->getStateInformation (mb);
            fx->setAttribute ("state", mb.toBase64Encoding());
        }

        return root.writeTo (f);
    }

    // Plugins "fijados": no se pueden quitar, mover ni reemplazar por accidente (solo se usa desde la interfaz).
    bool isPinned (const AudioPluginInstance* p) const { return pinnedFx.count (p) > 0; }
    void setPinned (const AudioPluginInstance* p, bool on) { if (on) pinnedFx.insert (p); else pinnedFx.erase (p); }
    std::set<const AudioPluginInstance*> pinnedFx;

    // Sesión nueva (Ctrl+N): vacía pistas, plugins del master, historial y valores por defecto.
    void newProject()
    {
        playing = false;
        clearUndo();
        ++undoSuspend;
        {
            std::vector<std::unique_ptr<Track>> old;
            {
                const SpinLock::ScopedLockType sl (lock);
                old.swap (tracks);
                busOrder.clear();
            }
        }
        {
            std::vector<std::unique_ptr<AudioPluginInstance>> oldFx;
            EnvList oldEnvs;
            {
                const SpinLock::ScopedLockType sl (lock);
                oldFx.swap (masterPlugins);
                oldEnvs.swap (masterEnvs);
                masterFxOff.clear();
            }
            for (auto& p : oldFx) p->releaseResources();
        }
        masterGain = 1.0f;
        bpm = 120.0;
        loopStart = 0; loopEnd = 0; loopOn = false;
        position = 0; startPos = 0;
        --undoSuspend;
        clearUndo();
    }

    bool loadProject (const File& f, String& err)
    {
        auto xml = XmlDocument::parse (f);
        if (xml == nullptr || ! xml->hasTagName ("LAPAUTA_PROJECT"))
        {
            err = "Archivo de proyecto no valido";
            return false;
        }

        playing = false;

        clearUndo();                       // proyecto nuevo = historial nuevo
        struct UndoOff                     // mientras carga no se guardan pasos; al terminar se limpia
        {
            Engine& e;
            explicit UndoOff (Engine& x) : e (x) { ++e.undoSuspend; }
            ~UndoOff() { --e.undoSuspend; e.clearUndo(); }
        } undoOff { *this };

        {
            std::vector<std::unique_ptr<Track>> old;
            {
                const SpinLock::ScopedLockType sl (lock);
                old.swap (tracks);
                busOrder.clear();      // apuntaba a las pistas viejas
            }
        }   // pistas viejas destruidas aquí

        {
            std::vector<std::unique_ptr<AudioPluginInstance>> oldFx;
            EnvList oldEnvs;
            {
                const SpinLock::ScopedLockType sl (lock);
                oldFx.swap (masterPlugins);
                oldEnvs.swap (masterEnvs);
                masterFxOff.clear();
            }
            for (auto& p : oldFx) p->releaseResources();
        }   // plugins viejos del master destruidos aquí

        masterGain = (float) xml->getDoubleAttribute ("master", 1.0);
        bpm = jlimit (20.0, 400.0, xml->getDoubleAttribute ("bpm", 120.0));
        gridId = xml->getIntAttribute ("grid", 4);
        loopStart = xml->getStringAttribute ("loopStart").getLargeIntValue();
        loopEnd = xml->getStringAttribute ("loopEnd").getLargeIntValue();
        loopOn = xml->getBoolAttribute ("loopOn", false);
        position = 0;
        startPos = 0;
        int missing = 0;

        std::vector<const XmlElement*> trackXml;

        for (auto* te : xml->getChildWithTagNameIterator ("TRACK"))
        {
            trackXml.push_back (te);
            auto* t = addTrack (te->getStringAttribute ("name", "Pista"), te->getBoolAttribute ("bus"));
            t->gain = (float) te->getDoubleAttribute ("gain", 1.0);
            t->uiHeight = jlimit (48, 400, te->getIntAttribute ("height", 96));
            t->color = (uint32) te->getStringAttribute ("color", "0").getLargeIntValue();
            t->pan = (float) te->getDoubleAttribute ("pan", 0.0);
            t->mute = te->getBoolAttribute ("mute");
            t->solo = te->getBoolAttribute ("solo");
            t->armed = te->getBoolAttribute ("armed");
            t->inputChannel = te->getIntAttribute ("input", 0);

            if (te->getBoolAttribute ("midi"))
            {
                t->sampler.prepare (sampleRate);
                t->preview.reset (sampleRate);
                t->scaleRoot = jlimit (0, 11, te->getIntAttribute ("scaleRoot", 0));
                t->scaleType = jlimit (0, (int) MidiScale::names().size() - 1, te->getIntAttribute ("scaleType", 0));
                t->scaleLock = te->getBoolAttribute ("scaleLock", false);

                for (auto* me : te->getChildWithTagNameIterator ("MIDIITEM"))
                {
                    auto mi = std::make_unique<MidiItem>();
                    mi->name = me->getStringAttribute ("name", "MIDI");
                    mi->startSample = me->getStringAttribute ("start").getLargeIntValue();
                    mi->lenBeats = jmax (1.0, me->getDoubleAttribute ("beats", 4.0));
                    for (auto* ne : me->getChildWithTagNameIterator ("N"))
                    {
                        MidiNoteEv nt;
                        nt.start = ne->getDoubleAttribute ("s");
                        nt.len = jmax (0.03, ne->getDoubleAttribute ("l", 1.0));
                        nt.note = jlimit (0, 127, ne->getIntAttribute ("n", 60));
                        nt.vel = jlimit (1, 127, ne->getIntAttribute ("v", 100));
                        mi->notes.push_back (nt);
                    }
                    attachMidiItem (*t, std::move (mi));
                }

                if (auto* se = te->getChildByName ("SAMPLER"))
                {
                    samplerSetRoot (*t, se->getIntAttribute ("root", 60));
                    const File kf (se->getStringAttribute ("key"));
                    if (kf != File() && ! samplerSetKey (*t, kf)) ++missing;
                    for (auto* pe : se->getChildWithTagNameIterator ("PAD"))
                        if (! samplerSetPad (*t, pe->getIntAttribute ("note", 36), File (pe->getStringAttribute ("file")))) ++missing;
                }
                t->isMidi = true;
            }

            for (auto* ce : te->getChildWithTagNameIterator ("CLIP"))
            {
                if (auto c = loadClip (File (ce->getStringAttribute ("file"))))
                {
                    const int64 start = ce->getStringAttribute ("start").getLargeIntValue();
                    const int64 off = ce->getStringAttribute ("offset").getLargeIntValue();
                    const int64 len = ce->getIntAttribute ("len", 0);
                    const int64 fullLen = c->audio.getNumSamples();

                    // clip recortado o dividido: se queda solo con su tramo del archivo
                    if (len > 0 && off >= 0 && off + len <= fullLen && (off > 0 || len < fullLen))
                        c = makeSub (*c, 0, off, off + len, start);

                    c->startSample = start;
                    c->fadeInSamples = jmax (0, ce->getIntAttribute ("fadein", 0));
                    c->fadeOutSamples = jmax (0, ce->getIntAttribute ("fadeout", 0));
                    c->gain = (float) jlimit (0.0, 4.0, ce->getDoubleAttribute ("gain", 1.0));
                    Clip* rawClip = c.get();
                    addClip (*t, std::move (c));
                    for (auto* fx : ce->getChildWithTagNameIterator ("FX"))
                    {
                        PluginDescription d;
                        auto* de = fx->getChildByName ("PLUGIN");
                        if (de == nullptr || ! d.loadFromXml (*de)) { ++missing; continue; }
                        String perr;
                        if (auto inst = host.create (d, sampleRate, maxBlock, perr))
                        {
                            MemoryBlock mb;
                            if (mb.fromBase64Encoding (fx->getStringAttribute ("state")))
                                inst->setStateInformation (mb.getData(), (int) mb.getSize());
                            auto* raw = inst.get();
                            Track& holder = clipFx (*rawClip);
                            addPlugin (holder, std::move (inst));
                            if (fx->getBoolAttribute ("bypass", false)) setFxOff (&holder, raw, true);
                        }
                        else ++missing;
                    }
                }
                else ++missing;
            }

            std::vector<AudioPluginInstance*> orig;    // posición original del plugin -> instancia (nullptr si no cargó)
            for (auto* fx : te->getChildWithTagNameIterator ("FX"))
            {
                PluginDescription d;
                auto* de = fx->getChildByName ("PLUGIN");
                if (de == nullptr || ! d.loadFromXml (*de)) { orig.push_back (nullptr); ++missing; continue; }

                String perr;
                if (auto inst = host.create (d, sampleRate, maxBlock, perr))
                {
                    MemoryBlock mb;
                    if (mb.fromBase64Encoding (fx->getStringAttribute ("state")))
                        inst->setStateInformation (mb.getData(), (int) mb.getSize());
                    auto* raw = inst.get();
                    addPlugin (*t, std::move (inst));
                    if (fx->getBoolAttribute ("bypass", false)) setFxOff (t, raw, true);
                    orig.push_back (raw);
                }
                else { orig.push_back (nullptr); ++missing; }
            }

            loadEnvelopes (*te, t->envs, orig);

            t->monitor = te->getBoolAttribute ("monitor", false);
            if (auto* ie = te->getChildByName ("INPUTFX"))
                for (auto* fx : ie->getChildWithTagNameIterator ("FX"))
                {
                    PluginDescription d;
                    auto* de = fx->getChildByName ("PLUGIN");
                    if (de == nullptr || ! d.loadFromXml (*de)) { ++missing; continue; }

                    String perr;
                    if (auto inst = host.create (d, sampleRate, maxBlock, perr))
                    {
                        MemoryBlock mb;
                        if (mb.fromBase64Encoding (fx->getStringAttribute ("state")))
                            inst->setStateInformation (mb.getData(), (int) mb.getSize());
                        addInputPlugin (*t, std::move (inst));
                    }
                    else ++missing;
                }
        }

        // Reconectar salidas y envíos (ya existen todas las pistas)
        auto at = [this] (int idx) -> Track*
        {
            return isPositiveAndBelow (idx, (int) tracks.size()) ? tracks[(size_t) idx].get() : nullptr;
        };
        for (size_t i = 0; i < trackXml.size() && i < tracks.size(); ++i)
        {
            auto* te = trackXml[i];
            auto& t = *tracks[i];
            {
                Track* outT = at (te->getIntAttribute ("out", -1));
                if (t.isBus.load()) setOutput (&t, outT);       // valida que no haya lazos
                else t.outputBus = outT;
            }
            // envíos nuevos (<SEND to= level=>) y, para proyectos viejos, send0/lvl0 y send1/lvl1
            for (auto* se : te->getChildWithTagNameIterator ("SEND"))
            {
                Track* dst = at (se->getIntAttribute ("to", -1));
                if (setSendLevel (&t, dst, (float) se->getDoubleAttribute ("level", 1.0)))
                    if (auto* sd = getSend (&t, dst))
                    {
                        sd->pan = (float) se->getDoubleAttribute ("pan", 0.0);
                        sd->mute = se->getBoolAttribute ("mute", false);
                    }
            }
            for (int s = 0; s < 2; ++s)
                if (te->hasAttribute ("send" + String (s)))
                    setSendLevel (&t, at (te->getIntAttribute ("send" + String (s), -1)),
                                  (float) te->getDoubleAttribute ("lvl" + String (s), 0.0));
        }

        std::vector<AudioPluginInstance*> origMaster;
        if (auto* mfx = xml->getChildByName ("MASTERFX"))
            for (auto* fx : mfx->getChildWithTagNameIterator ("FX"))
            {
                PluginDescription d;
                auto* de = fx->getChildByName ("PLUGIN");
                if (de == nullptr || ! d.loadFromXml (*de)) { origMaster.push_back (nullptr); ++missing; continue; }

                String perr;
                if (auto inst = host.create (d, sampleRate, maxBlock, perr))
                {
                    MemoryBlock mb;
                    if (mb.fromBase64Encoding (fx->getStringAttribute ("state")))
                        inst->setStateInformation (mb.getData(), (int) mb.getSize());
                    auto* raw = inst.get();
                    addMasterPlugin (std::move (inst));
                    if (fx->getBoolAttribute ("bypass", false)) setFxOff (nullptr, raw, true);
                    origMaster.push_back (raw);
                }
                else { origMaster.push_back (nullptr); ++missing; }
            }

        if (auto* menv = xml->getChildByName ("MASTERENV"))
            loadEnvelopes (*menv, masterEnvs, origMaster);

        if (missing > 0)
            err = String (missing) + " elemento(s) no se pudieron cargar (archivo o plugin faltante)";
        return true;
    }

    // ------------------------- Callback de audio ---------------------------
    void audioDeviceAboutToStart (AudioIODevice* d) override
    {
        const double sr = d->getCurrentSampleRate();
        const int bs = d->getCurrentBufferSizeSamples();

        const SpinLock::ScopedLockType sl (lock);
        sampleRate = sr;
        blockSize = bs;
        maxBlock = jmax (bs, 2048);
        mix.setSize (8, maxBlock);
        clipFxBuf.setSize (8, maxBlock);
        clickBuf.assign ((size_t) maxBlock, 0.0f);

        for (auto& p : masterPlugins)
        {
            p->setRateAndBufferSizeDetails (sr, maxBlock);
            p->prepareToPlay (sr, maxBlock);
            p->setPlayHead (this);       // los plugins (afinadores, etc.) leen play/posición/BPM del DAW
        }

        for (auto& t : tracks)
        {
            t->buf.setSize (8, maxBlock);
            t->inBuf.setSize (8, maxBlock);
            t->sampler.prepare (sr);
            t->preview.reset (sr);
            for (auto& p : t->plugins)
            {
                p->setRateAndBufferSizeDetails (sr, maxBlock);
                p->prepareToPlay (sr, maxBlock);
                p->setPlayHead (this);       // los plugins (afinadores, etc.) leen play/posición/BPM del DAW
            }
            for (auto& p : t->inputPlugins)
            {
                p->setRateAndBufferSizeDetails (sr, maxBlock);
                p->prepareToPlay (sr, maxBlock);
                p->setPlayHead (this);       // los plugins (afinadores, etc.) leen play/posición/BPM del DAW
            }
            for (auto& c : t->clips)
                if (c->fx != nullptr)
                    for (auto& p : c->fx->plugins)
                    {
                        p->setRateAndBufferSizeDetails (sr, maxBlock);
                        p->prepareToPlay (sr, maxBlock);
                        p->setPlayHead (this);
                    }
        }
    }

    void audioDeviceStopped() override {}

    // --- ayudas de la exportación ---
    struct StemTap { Track* track; AudioBuffer<float> buf; };
    struct RenderTap { std::vector<StemTap> stems; };

    // Cambio de frecuencia de muestreo en flujo continuo (si la tarjeta no está a 44100/48000 como se pidió)
    struct StreamResampler
    {
        static constexpr int outBlock = 1024;
        double ratio = 1.0;
        LagrangeInterpolator li[2];
        std::vector<float> fifo[2];
        int64 produced = 0, totalIn = 0;
        float outL[outBlock] = {}, outR[outBlock] = {};

        void init (double srcRate, double dstRate) { ratio = srcRate / dstRate; }

        void feed (const float* l, const float* r, int n, const std::function<bool (const float*, const float*, int)>& emit)
        {
            fifo[0].insert (fifo[0].end(), l, l + n);
            fifo[1].insert (fifo[1].end(), r, r + n);
            totalIn += n;

            const int need = (int) std::ceil (outBlock * ratio) + 3;
            while ((int) fifo[0].size() >= need)
            {
                const int used = li[0].process (ratio, fifo[0].data(), outL, outBlock);
                li[1].process (ratio, fifo[1].data(), outR, outBlock);
                fifo[0].erase (fifo[0].begin(), fifo[0].begin() + used);
                fifo[1].erase (fifo[1].begin(), fifo[1].begin() + used);
                produced += outBlock;
                if (! emit (outL, outR, outBlock)) return;
            }
        }

        void finish (const std::function<bool (const float*, const float*, int)>& emit)
        {
            const int64 total = (int64) std::floor ((double) totalIn / ratio);
            while (produced < total)
            {
                const int m = (int) jmin<int64> (outBlock, total - produced);
                const int need = (int) std::ceil (m * ratio) + 3;
                while ((int) fifo[0].size() < need) { fifo[0].push_back (0.0f); fifo[1].push_back (0.0f); }

                const int used = li[0].process (ratio, fifo[0].data(), outL, m);
                li[1].process (ratio, fifo[1].data(), outR, m);
                fifo[0].erase (fifo[0].begin(), fifo[0].begin() + used);
                fifo[1].erase (fifo[1].begin(), fifo[1].begin() + used);
                produced += m;
                if (! emit (outL, outR, m)) return;
            }
        }
    };

    struct ExportSink
    {
        Track* track = nullptr;                 // nullptr = Master
        StemTap* stem = nullptr;
        File file;
        std::unique_ptr<AudioFormatWriter> wav;
        void* mp3 = nullptr;
        StreamResampler rs;
        std::vector<short> pcm;
        Random dither;
    };

    static void abortSinks (std::vector<std::unique_ptr<ExportSink>>& sinks)
    {
        for (auto& sk : sinks)
        {
            sk->wav.reset();
            if (sk->mp3 != nullptr) { char eb[64] = {}; lpMp3Close (sk->mp3, eb, 64); sk->mp3 = nullptr; }
            sk->file.deleteFile();
        }
    }

    // Escribe 'n' muestras ya en la frecuencia de salida (clip a ±1, dither en 16 bits)
    bool writeOut (ExportSink& sk, const float* l, const float* r, int n, const ExportSettings& st, String& err)
    {
        if (sk.mp3 != nullptr)
        {
            sk.pcm.resize ((size_t) n * 2);
            for (int i = 0; i < n; ++i)
            {
                sk.pcm[(size_t) i * 2]     = (short) jlimit (-32767, 32767, (int) std::lrint (l[i] * 32767.0f));
                sk.pcm[(size_t) i * 2 + 1] = (short) jlimit (-32767, 32767, (int) std::lrint (r[i] * 32767.0f));
            }
            char eb[256] = {};
            if (! lpMp3Write (sk.mp3, sk.pcm.data(), n, eb, 256)) { err = String::fromUTF8 (eb); return false; }
            return true;
        }

        AudioBuffer<float> tmp (2, n);
        tmp.copyFrom (0, 0, l, n);
        tmp.copyFrom (1, 0, r, n);
        if (st.bits == 16)
            for (int c = 0; c < 2; ++c)
            {
                auto* d = tmp.getWritePointer (c);
                for (int i = 0; i < n; ++i)
                    d[i] += (sk.dither.nextFloat() - sk.dither.nextFloat()) * (1.0f / 32768.0f);
            }
        for (int c = 0; c < 2; ++c)
            FloatVectorOperations::clip (tmp.getWritePointer (c), tmp.getReadPointer (c), -1.0f, 1.0f, n);

        if (! sk.wav->writeFromAudioSampleBuffer (tmp, 0, n)) { err = String::fromUTF8 ("No se pudo escribir el WAV (¿disco lleno?)"); return false; }
        return true;
    }

    bool deliver (ExportSink& sk, const float* l, const float* r, int n, const ExportSettings& st, String& err)
    {
        if (sk.rs.ratio == 1.0)
            return writeOut (sk, l, r, n, st, err);

        bool ok = true;
        sk.rs.feed (l, r, n, [&] (const float* a, const float* b, int m)
        {
            ok = writeOut (sk, a, b, m, st, err);
            return ok;
        });
        return ok;
    }

    bool finishResample (ExportSink& sk, const ExportSettings& st, String& err)
    {
        if (sk.rs.ratio == 1.0) return true;
        bool ok = true;
        sk.rs.finish ([&] (const float* a, const float* b, int m)
        {
            ok = writeOut (sk, a, b, m, st, err);
            return ok;
        });
        return ok;
    }

    RenderTap* tap = nullptr;       // solo durante la exportación por pistas

    // Información de transporte para los plugins (AudioPlayHead): estado de Play, posición, BPM y compás.
    // Sin esto los afinadores y otros plugins no saben cuándo se reproduce y no pueden escanear la voz.
    Optional<PositionInfo> getPosition() const override
    {
        PositionInfo info;
        const double sr = jmax (1.0, sampleRate);
        const double bp = jmax (1.0, bpm.load());
        const int64 p = blockPos.load();
        const double sec = (double) p / sr;
        const double ppq = sec * bp / 60.0;

        info.setTimeInSamples (p);
        info.setTimeInSeconds (sec);
        info.setBpm (bp);
        info.setTimeSignature (TimeSignature { 4, 4 });
        info.setPpqPosition (ppq);
        info.setPpqPositionOfLastBarStart (std::floor (ppq / 4.0) * 4.0);
        info.setIsPlaying (blockPlaying.load());
        info.setIsRecording (blockRec.load());
        info.setIsLooping (loopOn.load());
        return info;
    }

    // Mezcla un bloque: pistas, plugins, automatización, envíos, buses y canal Master. El resultado queda en 'mix'.
    // Lo usan el callback de audio y la exportación (render offline).
    void processMix (int64 pos, int n, bool isPlaying, bool isRec, bool useLoop, int len1, int64 lS,
                     const float* const* in, int numIn)
    {
        blockPos = pos;                    // posición de transporte que ven los plugins en este bloque
        blockPlaying = isPlaying;
        blockRec = isRec;

        bool anySolo = false;
        for (auto& t : tracks) if (t->solo) anySolo = true;

        // Los buses se limpian primero; luego pasada 0 = pistas normales, pasada 1 = buses.
        for (auto& t : tracks)
            if (t->isBus.load()) t->buf.clear (0, n);

        // pasada 0 = pistas normales; pasada 1 = buses en orden (un bus se procesa después de los que le envían)
        const int nTracks = (int) tracks.size();
        const int nBuses = (int) busOrder.size();
        for (int pass = 0; pass < 2; ++pass)
        for (int ti = 0, tcount = (pass == 0 ? nTracks : nBuses); ti < tcount; ++ti)
        {
            Track* const t = pass == 0 ? tracks[(size_t) ti].get() : busOrder[(size_t) ti];
            const bool bus = t->isBus.load();
            if (bus != (pass == 1)) continue;

            auto& b = t->buf;
            if (! bus) b.clear (0, n);

            if (isPlaying && ! bus)
                for (auto& c : t->clips)
                {
                    mixClipFx (*c, b, pos, 0, len1);
                    if (useLoop && len1 < n)
                        mixClipFx (*c, b, lS, len1, n - len1);
                }

            // Pista MIDI: las notas de sus items van al instrumento VST (primer plugin que acepta MIDI) y al sampler de la pista
            int instIdx = -1;
            if (! bus && t->isMidi.load())
            {
                midiBlock.clear();
                t->preview.removeNextBlockOfMessages (midiBlock, n);
                if (isPlaying)
                {
                    t->midiWasPlaying = true;
                    gatherMidi (*t, pos, 0, len1, midiBlock);
                    if (useLoop && len1 < n)
                    {
                        midiBlock.addEvent (MidiMessage::allNotesOff (1), len1);      // el bucle vuelve al inicio: se cortan las notas
                        gatherMidi (*t, lS, len1, n - len1, midiBlock);
                    }
                }
                else if (t->midiWasPlaying)
                {
                    t->midiWasPlaying = false;
                    midiBlock.addEvent (MidiMessage::allNotesOff (1), 0);
                }

                midiForSampler = midiBlock;                   // el plugin puede cambiar su copia; el sampler usa la suya
                for (size_t k = 0; k < t->plugins.size(); ++k)
                    if (t->plugins[k]->acceptsMidi()) { instIdx = (int) k; break; }
                if (instIdx >= 0)
                {
                    auto* ip = t->plugins[(size_t) instIdx].get();
                    processPluginMidi (*ip, b, n, isBypassed (t->envs, ip, pos) || isOff (t->fxOff, ip), midiBlock);
                }
                t->sampler.process (b, n, midiForSampler);
            }

            // Entrada de la tarjeta -> Input FX -> grabación (y monitor). Solo se procesa si hace falta.
            if (! bus && t->armed.load() && in != nullptr && numIn > 0
                && ((isRec && t->writer != nullptr) || t->monitor.load()))
            {
                const int ch = jmin ((int) t->inputChannel.load(), numIn - 1);
                if (in[ch] != nullptr)
                {
                    auto& ib = t->inBuf;
                    ib.copyFrom (0, 0, in[ch], n);
                    ib.copyFrom (1, 0, in[ch], n);

                    if (! t->inputPlugins.empty())
                    {
                        for (auto& p : t->inputPlugins)
                            processPlugin (*p, ib, n, false);

                        ib.addFrom (0, 0, ib, 1, 0, n);      // vuelve a mono (promedio) para grabar la voz en 1 canal
                        ib.applyGain (0, 0, n, 0.5f);
                    }

                    if (isRec && t->writer != nullptr)
                    {
                        const float* data[1] = { ib.getReadPointer (0) };
                        t->writer->write (data, n);
                    }

                    if (t->monitor.load())                   // escuchar la voz (ya con efectos) por la pista
                    {
                        b.addFrom (0, 0, ib, 0, 0, n);
                        b.addFrom (1, 0, ib, 0, 0, n);
                    }
                }
            }

            // Automatización: los parámetros de plugins se envían antes de procesar el bloque;
            // volumen, pan y mute actúan junto al fader (el fader sirve de ajuste fino, "trim").
            applyParamEnvelopes (t->envs, pos);

            float envGain = 1.0f, envPan = 0.0f;
            bool envMuted = false;
            for (auto& e : t->envs)
            {
                if (! e->hasEffect()) continue;
                const float v = e->valueAt (pos);
                if (e->target == envVolume)    envGain = envToGain (v);
                else if (e->target == envPan)  envPan = v * 2.0f - 1.0f;
                else if (e->target == envMute) envMuted = v >= 0.5f;
            }

            {
                int k = 0;
                for (auto& p : t->plugins)
                {
                    if (k++ == instIdx) continue;                // el instrumento ya sonó arriba
                    processPlugin (*p, b, n, isBypassed (t->envs, p.get(), pos) || isOff (t->fxOff, p.get()));
                }
            }

            const bool silent = t->mute.load() || envMuted || (! bus && anySolo && ! t->solo.load());
            const float g = silent ? 0.0f : t->gain.load() * envGain;
            const float pn = jlimit (-1.0f, 1.0f, t->pan.load() + envPan);
            const float gl = g * (pn > 0 ? 1.0f - pn : 1.0f);
            const float gr = g * (pn < 0 ? 1.0f + pn : 1.0f);
            if (t->lastGL < 0.0f) { t->lastGL = gl; t->lastGR = gr; }
            b.applyGainRamp (0, 0, n, t->lastGL, gl);       // rampa dentro del bloque: sin chasquidos
            b.applyGainRamp (1, 0, n, t->lastGR, gr);
            t->lastGL = gl;
            t->lastGR = gr;

            t->peakL = jmax (b.getMagnitude (0, 0, n), t->peakL.load() * 0.85f);
            t->peakR = jmax (b.getMagnitude (1, 0, n), t->peakR.load() * 0.85f);

            if (tap != nullptr)           // exportación por pistas (stems): se copia la salida de la pista (con FX y fader)
                for (auto& st : tap->stems)
                    if (st.track == t)
                    {
                        st.buf.copyFrom (0, 0, b, 0, 0, n);
                        st.buf.copyFrom (1, 0, b, 1, 0, n);
                    }

            // Envíos (post-fader) hacia buses. Las pistas y también los buses pueden enviar; un bus solo envía a
            // buses que se procesan después de él (busRank mayor): así nunca hay realimentación.
            for (auto& sd : t->sends)
            {
                Track* st = sd->target.load();
                const float lvl = sd->level.load();
                if (st != nullptr && st != t && st->isBus.load() && lvl > 0.0f && ! sd->mute.load() && st->busRank > t->busRank)
                {
                    const float sp = jlimit (-1.0f, 1.0f, sd->pan.load());
                    st->buf.addFrom (0, 0, b, 0, 0, n, lvl * (sp > 0.0f ? 1.0f - sp : 1.0f));
                    st->buf.addFrom (1, 0, b, 1, 0, n, lvl * (sp < 0.0f ? 1.0f + sp : 1.0f));
                }
            }

            // Salida: a un bus o al Master
            Track* o = t->outputBus.load();
            if (o != nullptr && o != t && o->isBus.load() && (! bus || o->busRank > t->busRank))
            {
                o->buf.addFrom (0, 0, b, 0, 0, n);
                o->buf.addFrom (1, 0, b, 1, 0, n);
            }
            else
            {
                mix.addFrom (0, 0, b, 0, 0, n);
                mix.addFrom (1, 0, b, 1, 0, n);
            }
        }

        // Canal Master: automatización y plugins en cadena antes del volumen general
        applyParamEnvelopes (masterEnvs, pos);

        float masterEnvGain = 1.0f;
        for (auto& e : masterEnvs)
            if (e->target == envVolume && e->hasEffect())
                masterEnvGain = envToGain (e->valueAt (pos));

        for (auto& p : masterPlugins)
            processPlugin (*p, mix, n, isBypassed (masterEnvs, p.get(), pos) || isOff (masterFxOff, p.get()));

        const float mg = masterGain.load() * masterEnvGain;
        if (lastMasterG < 0.0f) lastMasterG = mg;
        mix.applyGainRamp (0, n, lastMasterG, mg);
        lastMasterG = mg;
    }

    void audioDeviceIOCallbackWithContext (const float* const* in, int numIn,
                                           float* const* out, int numOut,
                                           int n, const AudioIODeviceCallbackContext&) override
    {
        for (int c = 0; c < numOut; ++c)
            if (out[c] != nullptr)
                FloatVectorOperations::clear (out[c], n);

        if (rendering.load()) return;          // se está exportando: el audio en vivo se detiene

        SpinLock::ScopedTryLockType sl (lock);
        if (! sl.isLocked() || n > maxBlock) return;

        mix.clear (0, n);
        const bool isPlaying = playing.load();
        const int64 pos = position.load();
        const bool isRec = recording.load();

        // Bucle: si el bloque cruza el final del bucle, la parte que sobra se toma del inicio del bucle.
        const int64 lS = loopStart.load(), lE = loopEnd.load();
        const bool useLoop = loopOn.load() && ! isRec && (lE - lS) >= n && pos < lE && pos + n >= lE;
        const int len1 = useLoop ? (int) (lE - pos) : n;

        const bool clickOn = isPlaying && metronome.load() && (int) clickBuf.size() >= n;
        if (clickOn)
        {
            renderMetronome (pos, 0, len1);
            if (useLoop && len1 < n)
                renderMetronome (lS, len1, n - len1);
        }

        processMix (pos, n, isPlaying, isRec, useLoop, len1, lS, in, numIn);

        if (numOut >= 2)
        {
            if (out[0]) FloatVectorOperations::copy (out[0], mix.getReadPointer (0), n);
            if (out[1]) FloatVectorOperations::copy (out[1], mix.getReadPointer (1), n);
            for (int c = 2; c < numOut; ++c) if (out[c]) FloatVectorOperations::clear (out[c], n);
        }
        else if (numOut == 1 && out[0] != nullptr)
        {
            FloatVectorOperations::copy (out[0], mix.getReadPointer (0), n);
            FloatVectorOperations::add (out[0], mix.getReadPointer (1), n);
            FloatVectorOperations::multiply (out[0], 0.5f, n);
        }

        // Metrónomo: va directo a la salida (no pasa por los efectos del Master ni por el medidor)
        if (clickOn)
            for (int c = 0; c < jmin (2, numOut); ++c)
                if (out[c] != nullptr)
                    FloatVectorOperations::add (out[c], clickBuf.data(), n);

        for (int c = 0; c < jmin (2, numOut); ++c)
            if (out[c] != nullptr)
                FloatVectorOperations::clip (out[c], out[c], -1.0f, 1.0f, n);

        masterPeakL = jmax (mix.getMagnitude (0, 0, n), masterPeakL.load() * 0.85f);
        masterPeakR = jmax (mix.getMagnitude (1, 0, n), masterPeakR.load() * 0.85f);

        // RMS del Master (ventana de ~300 ms, como un medidor de mezcla)
        {
            const double coef = std::exp (-(double) n / (0.3 * sampleRate));
            const double rl = mix.getRMSLevel (0, 0, n), rr = mix.getRMSLevel (1, 0, n);
            rmsMsL = rmsMsL * coef + rl * rl * (1.0 - coef);
            rmsMsR = rmsMsR * coef + rr * rr * (1.0 - coef);
            masterRmsL = (float) std::sqrt (rmsMsL);
            masterRmsR = (float) std::sqrt (rmsMsR);
        }

        if (isPlaying)
        {
            const int64 next = useLoop ? lS + (n - len1) : pos + n;

            // Fin de la canción: pasado el último clip (+1 s de cola para reverbs) se detiene y el cursor
            // vuelve a la posición de inicio. No aplica al grabar ni dentro de un bucle activo.
            bool finished = false;
            if (! isRec && ! useLoop && ! (loopOn.load() && pos < lE))
            {
                int64 endSample = 0;
                for (auto& t : tracks)
                    if (! t->isBus.load())
                        for (auto& c : t->clips)
                            endSample = jmax (endSample, c->startSample.load() + (int64) c->audio.getNumSamples());
                finished = endSample > 0 && next >= endSample + (int64) sampleRate;
            }

            // Si la interfaz movió el cursor durante este bloque, se respeta el cursor nuevo.
            int64 expected = pos;
            if (finished)
            {
                if (position.compare_exchange_strong (expected, startPos.load()))
                    playing = false;
            }
            else
                position.compare_exchange_strong (expected, next);
        }
    }

    // ------------------------------ Datos ----------------------------------
    AudioDeviceManager deviceManager;
    AudioFormatManager formats;
    AudioThumbnailCache thumbCache;
    PluginHost host;
    TimeSliceThread writerThread;   // debe declararse ANTES que 'tracks' (los writers dependen de él)

    std::vector<std::unique_ptr<Track>> tracks;
    std::vector<std::unique_ptr<AudioPluginInstance>> masterPlugins;   // cadena de efectos del canal Master
    EnvList masterEnvs;                                                // automatización del Master
    std::vector<AudioPluginInstance*> masterFxOff;                     // plugins del Master apagados (bypass)
    std::atomic<bool> rendering { false };                             // exportando: el callback de audio no toca nada
    std::atomic<bool> playing { false }, recording { false };
    std::atomic<int64> position { 0 };
    std::atomic<int64> startPos { 0 };                // posición de inicio: a donde vuelve el cursor al parar
    std::atomic<float> masterGain { 1.0f }, masterPeakL { 0.0f }, masterPeakR { 0.0f };
    std::atomic<float> masterRmsL { 0.0f }, masterRmsR { 0.0f };   // nivel RMS del Master (lineal)
    std::atomic<bool> metronome { false };                         // clic al tempo mientras se reproduce o graba
    std::atomic<float> metroVol { 0.5f };

    // Tempo, bucle y rejilla (la rejilla es solo de la interfaz, se guarda con el proyecto)
    std::atomic<double> bpm { 120.0 };
    std::atomic<int64> selStart { 0 }, selEnd { 0 };  // selección de tiempo (selEnd <= selStart = no hay)
    std::atomic<bool> loopOn { false };
    AudioBuffer<float> clipFxBuf;          // trabajo para los efectos de clip (hilo de audio)
    std::atomic<int64> blockPos { 0 };
    std::atomic<bool> blockPlaying { false }, blockRec { false };
    std::atomic<int64> loopStart { 0 }, loopEnd { 0 };
    int gridId = 4;                                   // 4 = 1/4 (ver la lista de rejillas en UI.h)

    double sampleRate = 44100.0;
    int blockSize = 512;
    int maxBlock = 2048;

private:
    // Metrónomo (hilo de audio): escribe el clic de las muestras [pos, pos+len) en clickBuf desde dstOff.
    // Un clic por tiempo (según el BPM); el primer tiempo de cada compás (4 tiempos) suena más agudo.
    void renderMetronome (int64 pos, int dstOff, int len)
    {
        if (len <= 0) return;
        const double beatLen = sampleRate * 60.0 / jmax (1.0, bpm.load());
        int64 k = (int64) std::ceil ((double) pos / beatLen);
        int64 trig = (int64) std::ceil ((double) k * beatLen);
        const int clickLength = (int) (0.035 * sampleRate);
        const float vol = metroVol.load();

        for (int i = 0; i < len; ++i)
        {
            if (pos + i == trig)
            {
                clickN = 0;
                clickFreq = (k % 4 == 0) ? 1600.0f : 1000.0f;
                ++k;
                trig = (int64) std::ceil ((double) k * beatLen);
            }

            float v = 0.0f;
            if (clickN < clickLength)
            {
                const float env = 1.0f - (float) clickN / (float) clickLength;
                v = std::sin (MathConstants<float>::twoPi * clickFreq * (float) clickN / (float) sampleRate) * env * env * vol;
                ++clickN;
            }
            clickBuf[(size_t) (dstOff + i)] = v;
        }
    }

    std::vector<float> clickBuf;            // clic del bloque actual
    int clickN = 1 << 30;                   // muestras desde el inicio del clic (grande = no suena)
    float clickFreq = 1000.0f;
    double rmsMsL = 0.0, rmsMsR = 0.0;      // energía media suavizada del Master (hilo de audio)

    // Mezcla la parte del clip que cae entre 'pos' y 'pos + n' (posición en la línea de tiempo)
    // dentro del buffer 'b', empezando en la muestra 'dstOff' del buffer.
    // Igual que mixClip, pero si el clip tiene efectos propios, el audio pasa primero por ellos
    void mixClipFx (Clip& c, AudioBuffer<float>& b, int64 pos, int dstOff, int n)
    {
        Track* f = c.fx.get();
        if (f == nullptr || f->plugins.empty() || clipFxBuf.getNumSamples() < n) { mixClip (c, b, pos, dstOff, n); return; }

        const int64 cs = c.startSample.load();
        const int64 ce = cs + c.audio.getNumSamples();
        if (n <= 0 || pos + n <= cs || pos >= ce) return;
        const int64 from = jmax (pos, cs), to = jmin (pos + n, ce);
        const int src = (int) (from - cs), len = (int) (to - from);

        clipFxBuf.clear (0, len);
        for (int ch = 0; ch < 2; ++ch)
            clipFxBuf.copyFrom (ch, 0, c.audio, ch, src, len);

        const int64 savedPos = blockPos.load();
        blockPos = from;
        for (auto& p : f->plugins)
            processPlugin (*p, clipFxBuf, len, isOff (f->fxOff, p.get()));
        blockPos = savedPos;

        mixClip (c, b, pos, dstOff, n, &clipFxBuf, src);
    }

    // 'ov' (opcional): audio ya procesado que sustituye al del clip; contiene 'len' muestras que empiezan en la muestra 'ovBase' del clip
    static void mixClip (Clip& c, AudioBuffer<float>& b, int64 pos, int dstOff, int n,
                         const AudioBuffer<float>* ov = nullptr, int ovBase = 0)
    {
        const int64 cs = c.startSample.load();
        const int64 ce = cs + c.audio.getNumSamples();
        if (n <= 0 || pos + n <= cs || pos >= ce) return;

        const int64 from = jmax (pos, cs), to = jmin (pos + n, ce);
        const int dst = dstOff + (int) (from - pos), src = (int) (from - cs), len = (int) (to - from);

        const int total = c.audio.getNumSamples();
        const int fi = jlimit (0, total, c.fadeInSamples.load());
        const int fo = jlimit (0, total, c.fadeOutSamples.load());

        const float cg = c.gain.load();
        if (cg <= 0.0f) return;

        if (fi == 0 && fo == 0)
        {
            for (int ch = 0; ch < 2; ++ch)
                b.addFrom (ch, dst, ov != nullptr ? *ov : c.audio, ch, ov != nullptr ? src - ovBase : src, len, cg);
            return;
        }

        // con fades: ganancia lineal por muestra (sube al entrar, baja al salir)
        for (int ch = 0; ch < 2; ++ch)
        {
            const float* in = (ov != nullptr ? *ov : c.audio).getReadPointer (ch) - (ov != nullptr ? ovBase : 0);
            float* out = b.getWritePointer (ch);
            for (int i = 0; i < len; ++i)
            {
                const int r = src + i;
                float g = cg;
                if (fi > 0 && r < fi)          g = cg * (float) r / (float) fi;
                if (fo > 0 && r >= total - fo) g = jmin (g, cg * (float) (total - r) / (float) fo);
                out[dst + i] += in[r] * g;
            }
        }
    }

    // --- automatización (hilo de audio) ---
    static void applyParamEnvelopes (EnvList& list, int64 pos)
    {
        for (auto& e : list)
        {
            if (e->target != envParam || e->param == nullptr || ! e->hasEffect()) continue;

            // Solo se envía cuando el valor de la curva cambia: así, si mueves el mando a mano
            // mientras la curva está quieta, tu ajuste se respeta.
            const float v = e->valueAt (pos);
            if (v != e->lastApplied)
            {
                e->param->setValue (v);
                e->lastApplied = v;
            }
        }
    }

    static bool isBypassed (const EnvList& list, AudioPluginInstance* p, int64 pos)
    {
        for (auto& e : list)
            if (e->target == envBypass && e->plugin == p && e->hasEffect())
                return e->valueAt (pos) >= 0.5f;
        return false;
    }

    // Igual que processPlugin, pero entregando notas MIDI (instrumentos VST)
    void processPluginMidi (AudioPluginInstance& p, AudioBuffer<float>& b, int n, bool bypassed, MidiBuffer& m)
    {
        const int nc = jmin (8, jmax (2, p.getTotalNumInputChannels(), p.getTotalNumOutputChannels()));
        for (int c = 2; c < nc; ++c) b.clear (c, 0, n);
        AudioBuffer<float> view (b.getArrayOfWritePointers(), nc, n);

        if (bypassed) { midi.clear(); p.processBlockBypassed (view, midi); }
        else          p.processBlock (view, m);
    }

    // Notas de los items de una pista que empiezan o terminan en [pos, pos+n); sus posiciones en el bloque = dstOff + ...
    void gatherMidi (Track& t, int64 pos, int dstOff, int n, MidiBuffer& out) const
    {
        if (n <= 0) return;
        const double spb = samplesPerBeat();
        const int64 end = pos + n;

        for (auto& it : t.midiItems)
        {
            const int64 is = it->startSample.load();
            const int64 ie = is + (int64) (it->lenBeats.load() * spb);
            if (ie <= pos || is >= end) continue;

            for (auto& nt : it->notes)
            {
                const int64 on = is + (int64) (nt.start * spb);
                if (on >= ie) continue;
                int64 off = jmin (ie, is + (int64) ((nt.start + nt.len) * spb));
                off = jmax (on + 2, off - 1);                  // la nota siguiente igual puede empezar justo donde ésta acaba

                if (on >= pos && on < end)
                    out.addEvent (MidiMessage::noteOn (1, nt.note, (uint8) jlimit (1, 127, nt.vel)), dstOff + (int) (on - pos));
                if (off >= pos && off < end)
                    out.addEvent (MidiMessage::noteOff (1, nt.note), dstOff + (int) (off - pos));
            }
        }
    }

    MidiBuffer midiBlock, midiForSampler;                 // trabajo del hilo de audio (pistas MIDI)

    void processPlugin (AudioPluginInstance& p, AudioBuffer<float>& b, int n, bool bypassed)
    {
        const int nc = jmin (8, jmax (2, p.getTotalNumInputChannels(), p.getTotalNumOutputChannels()));
        for (int c = 2; c < nc; ++c) b.clear (c, 0, n);
        AudioBuffer<float> view (b.getArrayOfWritePointers(), nc, n);
        midi.clear();

        if (bypassed) p.processBlockBypassed (view, midi);
        else          p.processBlock (view, midi);
    }

    // --- guardar / cargar envolventes ---
    static int indexOfPlugin (const PluginList& v, AudioPluginInstance* p)
    {
        for (size_t i = 0; i < v.size(); ++i)
            if (v[i].get() == p) return (int) i;
        return -1;
    }

    static String pointsToString (const Envelope& e)
    {
        String s;
        for (auto& p : e.points)
            s << String (p.sample) << ":" << String (p.value, 6) << ",";
        return s;
    }

    void saveEnvelopes (XmlElement& parent, const EnvList& list, const PluginList& plugins) const
    {
        for (auto& e : list)
        {
            auto* ee = parent.createNewChildElement ("ENV");
            ee->setAttribute ("target", e->target);
            ee->setAttribute ("plugin", indexOfPlugin (plugins, e->plugin));
            ee->setAttribute ("param", e->paramIndex);
            ee->setAttribute ("active", e->active.load());
            ee->setAttribute ("visible", e->visible);
            ee->setAttribute ("laneH", e->laneH);
            ee->setAttribute ("pts", pointsToString (*e));
        }
    }

    // 'orig' = plugins de esa pista/canal en el orden en que se guardaron (nullptr si no se pudo cargar)
    void loadEnvelopes (const XmlElement& parent, EnvList& list, const std::vector<AudioPluginInstance*>& orig)
    {
        for (auto* ee : parent.getChildWithTagNameIterator ("ENV"))
        {
            const int target = ee->getIntAttribute ("target", envVolume);
            AudioPluginInstance* plugin = nullptr;

            if (target == envParam || target == envBypass)
            {
                const int idx = ee->getIntAttribute ("plugin", -1);
                if (! isPositiveAndBelow (idx, (int) orig.size()) || orig[(size_t) idx] == nullptr)
                    continue;                                   // su plugin ya no está: se descarta
                plugin = orig[(size_t) idx];
            }

            auto* e = getOrCreateEnvelope (list, target, plugin, target == envParam ? ee->getIntAttribute ("param", -1) : -1);
            if (e == nullptr) continue;

            std::vector<EnvPoint> pts;
            for (auto& token : StringArray::fromTokens (ee->getStringAttribute ("pts"), ",", ""))
            {
                auto parts = StringArray::fromTokens (token, ":", "");
                if (parts.size() == 2)
                    pts.push_back (EnvPoint { jmax<int64> (0, parts[0].getLargeIntValue()),
                                              jlimit (0.0f, 1.0f, parts[1].getFloatValue()) });
            }
            std::sort (pts.begin(), pts.end(), [] (const EnvPoint& a, const EnvPoint& b) { return a.sample < b.sample; });

            const SpinLock::ScopedLockType sl (lock);
            e->active = ee->getBoolAttribute ("active", true);
            e->visible = ee->getBoolAttribute ("visible", false);
            e->laneH = jlimit (40, 300, ee->getIntAttribute ("laneH", 72));
            e->points = std::move (pts);
        }
    }

    std::vector<Track*> busOrder;      // buses en orden de proceso (solo con el lock)
    float lastMasterG = -1.0f;
    SpinLock lock;
    AudioBuffer<float> mix;
    MidiBuffer midi;
    int64 recStart = 0;
};
