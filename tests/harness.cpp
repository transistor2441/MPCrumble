// Test harness for MPCrumble: drives the plugin class directly with a synthetic techno kick.
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <map>
#include "mpc_plugin.h"
#define private public
#define protected public
#include "MPCrumble.cpp"   // compiled with -I src
#undef private
#undef protected

static const float SR = 44100.0f;

// kick: pitch sweep 160 -> f0 Hz, 320 ms decay, short click
static std::vector<float> makeKicks(float bpm, int beats, float f0, float gain = 0.8f, int skipEvery = 0)
{
    const int beatS = (int)(60.0f / bpm * SR);
    std::vector<float> x((size_t)(beatS * beats), 0.0f);
    for (int b = 0; b < beats; ++b)
    {
        if (skipEvery && (b % skipEvery) == skipEvery - 1) continue;
        double ph = 0;
        for (int i = 0; i < (int)(0.6f * SR) && b * beatS + i < (int)x.size(); ++i)
        {
            const float t = i / SR;
            const float f = f0 + (160.0f - f0) * std::exp(-t / 0.025f);
            ph += 2.0 * M_PI * f / SR;
            float a = std::exp(-t / 0.32f) * (t < 0.002f ? t / 0.002f : 1.0f);
            float click = (i < 60) ? 0.3f * std::exp(-i / 15.0f) * ((i * 7919 % 13) / 6.5f - 1.0f) : 0.0f;
            x[(size_t)(b * beatS + i)] += gain * (float)(std::sin(ph) * a) + click;
        }
    }
    return x;
}

static void writeWav(const char* path, const std::vector<float>& L, const std::vector<float>& R)
{
    FILE* f = std::fopen(path, "wb"); if (!f) return;
    const uint32_t n = (uint32_t)L.size(), bytes = n * 4;
    auto u32 = [&](uint32_t v) { std::fwrite(&v, 4, 1, f); }; auto u16 = [&](uint16_t v) { std::fwrite(&v, 2, 1, f); };
    std::fwrite("RIFF", 1, 4, f); u32(36 + bytes); std::fwrite("WAVEfmt ", 1, 8, f); u32(16); u16(1); u16(2);
    u32(44100); u32(44100 * 4); u16(4); u16(16); std::fwrite("data", 1, 4, f); u32(bytes);
    for (uint32_t i = 0; i < n; ++i) { int16_t a = (int16_t)std::lround(clamp(L[i], -1.f, 1.f) * 32767), b = (int16_t)std::lround(clamp(R[i], -1.f, 1.f) * 32767); std::fwrite(&a, 2, 1, f); std::fwrite(&b, 2, 1, f); }
    std::fclose(f);
}

struct Run { std::vector<float> L, R; int hits = 0; double secs = 0; std::vector<int> presetAtBlock; };

// Render input through the plugin with a running transport at bpm.
static Run render(MPCrumble& p, const std::vector<float>& in, float bpm, int block = 128,
                  std::function<void(int blockIndex, double ppq)> perBlock = nullptr)
{
    Run r; r.L.resize(in.size()); r.R.resize(in.size());
    std::vector<float> bl(block), br(block);
    double ppq = 0;
    int bi = 0;
    auto t0 = std::chrono::steady_clock::now();
    for (size_t pos = 0; pos < in.size(); pos += block, ++bi)
    {
        const int n = (int)std::min((size_t)block, in.size() - pos);
        if (perBlock) perBlock(bi, ppq);
        for (int i = 0; i < n; ++i) bl[i] = br[i] = in[pos + i];
        float* ins[2] = { bl.data(), br.data() };
        mpc::ScopedDenormalsOff noDenormals;   // what the framework's VST2 wrapper does around every process()
        mpc::ProcessContext ctx;
        ctx.inputs = ins; ctx.outputs = ins; ctx.numInputs = ctx.numOutputs = 2; ctx.numFrames = n; ctx.sampleRate = SR;
        ctx.transport.valid = ctx.transport.playing = ctx.transport.tempoValid = ctx.transport.ppqValid = true;
        ctx.transport.bpm = bpm; ctx.transport.ppqPos = ppq; ctx.transport.barStartPpq = std::floor(ppq / 4.0) * 4.0;
        p.process(ctx);
        if (p.hitLastBlock_) r.hits++;
        r.presetAtBlock.push_back(p.getInt(kPreset));
        for (int i = 0; i < n; ++i) { r.L[pos + i] = bl[i]; r.R[pos + i] = br[i]; }
        ppq += n * bpm / 60.0 / SR;
    }
    r.secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    return r;
}
static double bestOf(std::function<MPCrumble*()> make, const std::vector<float>& in, float bpm)
{
    double best = 1e9;
    for (int k = 0; k < 3; ++k) { MPCrumble* p = make(); Run r = render(*p, in, bpm); best = std::min(best, r.secs); delete p; }
    return 100.0 * best / (in.size() / SR);
}

static float rmsDb(const std::vector<float>& x, size_t from = 0, size_t to = 0)
{
    if (!to) to = x.size(); double s = 0; for (size_t i = from; i < to; ++i) s += x[i] * x[i];
    return 10.0f * std::log10((float)(s / std::max<size_t>(1, to - from)) + 1e-20f);
}
static float peakDb(const std::vector<float>& x) { float m = 0; for (float v : x) m = std::max(m, std::fabs(v)); return 20 * std::log10(m + 1e-20f); }
static bool finite(const std::vector<float>& x) { for (float v : x) if (!std::isfinite(v)) return false; return true; }

static void loadPreset(MPCrumble* p, int pr) { p->applyPreset(pr); p->set(kPreset, (float)pr); p->reset(); }
static MPCrumble* fresh()
{
    auto* p = new MPCrumble();
    p->prepare(SR, 128);
    p->reset();
    return p;
}

int main(int argc, char** argv)
{
    std::string mode = argc > 1 ? argv[1] : "all";
    const float bpm = 128.0f;
    const int bars = 8;

    if (mode == "all" || mode == "detect")
    {
        std::printf("== Detection and pitch ==\n");
        for (float f0 : { 42.0f, 50.0f, 58.0f, 65.0f })
            for (float g : { 0.8f, 0.15f })
            {
                auto in = makeKicks(bpm, bars * 4, f0, g);
                MPCrumble* p = fresh();
                int hits = 0; float hz = 0;
                for (size_t i = 0; i < in.size(); ++i) { if (p->det_.process(in[i])) hits++; }
                hz = p->det_.kickHz();
                std::printf("f0 %5.1f Hz gain %.2f: hits %d / %d, tracked %.1f Hz\n", f0, g, hits, bars * 4, hz);
                delete p;
            }
        // hats / bleed should not trigger
        {
            MPCrumble* p = fresh();
            auto in = makeKicks(bpm, 32, 50.0f);
            Xorshift32 rng(7);
            const int beatS = (int)(60.0f / bpm * SR);
            for (int b = 0; b < 32; ++b) for (int i = 0; i < 2000; ++i)   // offbeat hats
                in[(size_t)(b * beatS + beatS / 2 + i)] += 0.4f * rng.nextBipolar() * std::exp(-i / 300.0f);
            int hits = 0; for (float v : in) if (p->det_.process(v)) hits++;
            std::printf("with loud offbeat hats: hits %d / 32\n", hits);
            delete p;
        }
        // a long 808-style tail followed by kicks at 1/8 notes (fast)
        {
            MPCrumble* p = fresh();
            auto in = makeKicks(bpm * 2, 32, 50.0f);
            int hits = 0; for (float v : in) if (p->det_.process(v)) hits++;
            std::printf("kicks every 1/8 at 128 bpm: hits %d / 32\n", hits);
            delete p;
        }
    }

    if (mode == "all" || mode == "presets")
    {
        std::printf("\n== Presets (rumble solo RMS / full mix peak) ==\n");
        auto in = makeKicks(bpm, 4 * 4, 50.0f);
        for (int pr = 0; pr < kPresets; ++pr)
        {
            MPCrumble* p = fresh();
            loadPreset(p, pr);
            Run full = render(*p, in, bpm);
            MPCrumble* q = fresh(); loadPreset(q, pr); q->set(kSolo, 1.0f);
            Run solo = render(*q, in, bpm);
            char path[256]; std::snprintf(path, sizeof path, "build/test/preset_%02d.wav", pr);
            writeWav(path, full.L, full.R);
            std::printf("%2d %-13s solo rms %6.1f dB  mix peak %6.1f dB  finite %d  side/mid %5.1f dB\n", pr, kPresetNames[pr],
                        rmsDb(solo.L, (size_t)SR, solo.L.size()), peakDb(full.L), finite(full.L) && finite(full.R),
                        [&] { std::vector<float> m(solo.L.size()), s(solo.L.size());
                              for (size_t i = 0; i < m.size(); ++i) { m[i] = solo.L[i] + solo.R[i]; s[i] = solo.L[i] - solo.R[i]; }
                              return rmsDb(s) - rmsDb(m); }());
            delete p; delete q;
        }
        std::printf("-- browser-only extras --\n");
        for (int pr = 0; pr < kExtras; ++pr)
        {
            auto load = [&](MPCrumble* m) { for (int i = 0; i < kNumParams; ++i) if (isPresetParam(i)) m->set(i, m->extra_[pr][i]); m->reset(); };
            MPCrumble* p = fresh(); load(p); Run full = render(*p, in, bpm);
            MPCrumble* q = fresh(); load(q); q->set(kSolo, 1.0f); Run solo = render(*q, in, bpm);
            char path[256]; std::snprintf(path, sizeof path, "build/test/extra_%02d.wav", pr);
            writeWav(path, full.L, full.R);
            std::printf("%2d %-13s solo rms %6.1f dB  mix peak %6.1f dB  finite %d\n", 16 + pr, kExtraNames[pr],
                        rmsDb(solo.L, (size_t)SR, solo.L.size()), peakDb(full.L), finite(full.L) && finite(full.R));
            delete p; delete q;
        }
        std::printf("kick alone rms %6.1f dB\n", rmsDb(in));
    }

    if (mode == "all" || mode == "modules")
    {
        std::printf("\n== Each module alone in slot 1 (solo, Char 40, Time 50, Tone 300) ==\n");
        auto in = makeKicks(bpm, 4 * 4, 50.0f);
        for (int m = 1; m < rumble::kNumModules; ++m)
        {
            MPCrumble* p = fresh();
            loadPreset(p, 0);
            for (int s = 0; s < kSlots; ++s) p->set(sp(s, sModule), 0);
            p->set(sp(0, sModule), (float)m); p->set(sp(0, sLevel), 0); p->set(sp(0, sTone), 300);
            p->set(sp(0, sChar), 40); p->set(sp(0, sTime), 50);
            p->set(kSolo, 1.0f); p->set(kDuckSrc, 1); p->reset();
            Run r = render(*p, in, bpm);
            char path[256]; std::snprintf(path, sizeof path, "build/test/module_%s.wav", rumble::moduleNames()[m]);
            writeWav(path, r.L, r.R);
            std::printf("%-7s rms %6.1f dB peak %6.1f dB finite %d\n", rumble::moduleNames()[m], rmsDb(r.L, (size_t)SR, r.L.size()), peakDb(r.L), finite(r.L));
            delete p;
        }
    }

    if (mode == "all" || mode == "cpu")
    {
        std::printf("\n== CPU, 4 slots of the same module, 10 s at 128 frames (desktop) ==\n");
        auto in = makeKicks(bpm, 21, 50.0f);
        for (int m = 1; m < rumble::kNumModules; ++m)
            std::printf("%-7s x4 %.2f %% of real time\n", rumble::moduleNames()[m], bestOf([&] { MPCrumble* p = fresh();
                for (int s = 0; s < kSlots; ++s) { p->set(sp(s, sModule), (float)m); p->set(sp(s, sOffbeat), s * 10.0f); p->set(sp(s, sGroove), 1); }
                p->set(kPump, 50); p->set(kGlue, 50); p->set(kDrive, 50); p->set(kDuckSrc, 3); p->reset(); return p; }, in, bpm));
        std::printf("all slots Off (detector + master only): %.2f %%\n", bestOf([&] { MPCrumble* p = fresh();
                for (int s = 0; s < kSlots; ++s) p->set(sp(s, sModule), 0); p->reset(); return p; }, in, bpm));
        for (int pr = 0; pr < kPresets; ++pr)
            std::printf("preset %-13s %.2f %%\n", kPresetNames[pr], bestOf([&] { MPCrumble* p = fresh(); loadPreset(p, pr); return p; }, in, bpm));
    }

    if (mode == "all" || mode == "live")
    {
        std::printf("\n== Live preset changes through the Ctrl bus ==\n");
        auto in = makeKicks(bpm, 16, 50.0f);
        mpcrumble::Bus* bus = mpcrumble::acquireBus();
        const double beatBlocks = 60.0 / bpm * SR / 128.0;
        for (int mode2 = 0; mode2 < 4; ++mode2)
        {
            MPCrumble* p = fresh(); p->set(kChangeAt, (float)mode2); p->reset();
            int requestBlock = (int)(beatBlocks * 5.3);   // in the middle of beat 6 (bar 2)
            int appliedBlock = -1;
            render(*p, in, bpm, 128, [&](int b, double) {
                if (b == requestBlock) mpcrumble::postPreset(bus, 0, 6);   // link A, preset 7 (Kessel)
                if (appliedBlock < 0 && b > requestBlock && p->getInt(sp(0, sModule)) == rumble::kKessel) appliedBlock = b;
            });
            static const char* names[4] = { "Now", "Kick", "Beat", "Bar" };
            std::printf("Change At %-4s: requested at beat %.2f, applied at beat %.2f (preset param %d)\n", names[mode2],
                        requestBlock / beatBlocks, appliedBlock / beatBlocks, p->getInt(kPreset));
            delete p;
        }
        // link isolation: a post on link B must not move an instance on link A
        {
            MPCrumble* p = fresh(); p->set(kChangeAt, 0); p->reset();
            render(*p, in, bpm, 128, [&](int b, double) { if (b == 10) mpcrumble::postPreset(bus, 1, 9); });
            std::printf("post on link B, instance on A: preset %d (expect 0)\n", p->getInt(kPreset));
            delete p;
        }
        // store + recall
        {
            MPCrumble* p = fresh(); p->set(kChangeAt, 0); p->reset();
            p->set(kPreset, 3); render(*p, std::vector<float>(1280, 0.0f), bpm);
            p->set(sp(0, sTone), 777.0f); p->set(kStore, 1.0f); render(*p, std::vector<float>(256, 0.0f), bpm);
            p->set(kPreset, 0); render(*p, std::vector<float>(256, 0.0f), bpm);
            const float a = p->get(sp(0, sTone));
            p->set(kPreset, 3); render(*p, std::vector<float>(256, 0.0f), bpm);
            std::printf("store: preset 0 tone %.0f, preset 3 recalled tone %.0f (expect 777), store switch back to %d\n",
                        a, p->get(sp(0, sTone)), p->getInt(kStore));
            // state round trip keeps the stored table
            std::vector<uint8_t> chunk = p->internalSaveState();
            MPCrumble* q = fresh();
            q->internalLoadState(chunk.data(), chunk.size()); q->reset();
            q->set(kPreset, 0); render(*q, std::vector<float>(256, 0.0f), bpm);
            q->set(kPreset, 3); render(*q, std::vector<float>(256, 0.0f), bpm);
            std::printf("after project save/load: preset 3 tone %.0f (expect 777)\n", q->get(sp(0, sTone)));
            delete p; delete q;
        }
        // v1.1: what a loaded state does to the live bank
        {
            auto run0 = [&](MPCrumble* m) { render(*m, std::vector<float>(256, 0.0f), bpm); };
            // a state saved with the factory bank (like a factory .xpl) must not wipe a stored bank
            MPCrumble* factoryState = fresh(); loadPreset(factoryState, 6);
            std::vector<uint8_t> fchunk = factoryState->internalSaveState();
            MPCrumble* user = fresh(); user->set(kChangeAt, 0); user->reset();
            user->set(kPreset, 2); run0(user); user->set(sp(0, sTone), 555.0f); user->set(kStore, 1.0f); run0(user);
            user->internalLoadState(fchunk.data(), fchunk.size()); user->reset();
            std::printf("factory state loaded: sound = %s, stored preset 3 tone %.0f (expect 555 kept)\n",
                        rumble::moduleNames()[user->getInt(sp(0, sModule))], user->table_[2][sp(0, sTone)]);
            // a user state with a modified bank brings its bank along
            std::vector<uint8_t> uchunk = user->internalSaveState();
            MPCrumble* other = fresh();
            other->internalLoadState(uchunk.data(), uchunk.size()); other->reset();
            std::printf("user state with bank loaded elsewhere: preset 3 tone %.0f (expect 555)\n", other->table_[2][sp(0, sTone)]);
            // restore puts the factory sound back
            other->set(kChangeAt, 0); other->set(kPreset, 2); run0(other); other->set(kRestore, 1.0f); run0(other);
            std::printf("restore: preset 3 tone %.0f (factory %.0f), switch back to %d, heard now %.0f\n",
                        other->table_[2][sp(0, sTone)], other->factory_[2][sp(0, sTone)], other->getInt(kRestore), other->get(sp(0, sTone)));
            // a 1.0 project (extra state v1) still loads its bank
            std::vector<uint8_t> v1(3 * 4 + sizeof(user->table_));
            const uint32_t h1[3] = { 0x524D4254u, 1u, (uint32_t)kNumParams };
            std::memcpy(v1.data(), h1, 12); std::memcpy(v1.data() + 12, user->table_, sizeof(user->table_));
            MPCrumble* old = fresh(); old->loadExtraState(v1.data(), v1.size()); old->reset();
            std::printf("v1.0 extra state: preset 3 tone %.0f (expect 555)\n", old->table_[2][sp(0, sTone)]);
            delete factoryState; delete user; delete other; delete old;
        }
        // v1.4: the MPC's preset menu (programs) and the Sound browser
        {
            auto run0 = [&](MPCrumble* m) { render(*m, std::vector<float>(256, 0.0f), bpm); };
            MPCrumble* m = fresh(); m->set(kChangeAt, 0); m->reset();
            m->set(kOutput, -6.0f); m->set(kKick, -3.0f); m->set(kLink, 3); m->set(kPreset, 5); run0(m);
            const int target = 20;
            m->setProgram(target); m->reset(); run0(m);
            std::printf("program %d '%s': output %.1f kick %.1f link %d slot %d (expect -6 -3 3 5 kept), sound param %d, slot1 module %s\n",
                        target, m->programName(target), m->get(kOutput), m->get(kKick), m->getInt(kLink), m->getInt(kPreset),
                        m->getInt(kSound), rumble::moduleNames()[m->getInt(sp(0, sModule))]);
            m->set(kSound, 45.0f); run0(m);
            std::printf("Sound browser -> '%s': slot1 module %s, slot still %d\n", m->soundLabel(45).c_str(),
                        rumble::moduleNames()[m->getInt(sp(0, sModule))], m->getInt(kPreset));
            // a project load must keep the levels it carries, even though the program number differs
            std::vector<uint8_t> chunk = m->internalSaveState();
            MPCrumble* q = fresh(); q->setProgram(3); q->reset(); run0(q);
            q->internalLoadState(chunk.data(), chunk.size()); q->reset(); run0(q);
            std::printf("project load: output %.1f link %d (expect -6 3)\n", q->get(kOutput), q->getInt(kLink));
            int longest = 0; for (int k = 0; k < m->numPrograms(); ++k) longest = std::max(longest, (int)std::strlen(m->programName(k)));
            std::printf("%d programs, longest name %d chars (max 24); first '%s', last '%s'\n", m->numPrograms(), longest,
                        m->programName(0), m->programName(m->numPrograms() - 1));
            delete m; delete q;
        }
        // a whole set: switch presets every bar, check for clicks (largest sample jump vs. no-switch run)
        {
            auto in2 = makeKicks(bpm, 64, 50.0f);
            MPCrumble* p = fresh(); p->set(kChangeAt, 1); p->reset();
            const int barBlocks = (int)(beatBlocks * 4);
            Run r = render(*p, in2, bpm, 128, [&](int b, double) { if (b % barBlocks == barBlocks / 2) mpcrumble::postPreset(bus, 0, (b / barBlocks) % 16); });
            writeWav("build/test/live_switching.wav", r.L, r.R);
            std::printf("16 switches, one per bar: finite %d, peak %.1f dB\n", finite(r.L) && finite(r.R), peakDb(r.L));
            delete p;
        }
    }

    if (mode == "all" || mode == "hilbert")
    {
        rumble::Hilbert h; h.reset();
        // feed 200 Hz, measure the ratio of |re + j im| stability (should be ~constant for an analytic signal)
        float mn = 1e9f, mx = 0;
        for (int i = 0; i < 44100; ++i)
        {
            float re, im; h.process(std::sin(2 * M_PI * 200.0 * i / SR), re, im);
            if (i > 4410) { float m = std::sqrt(re * re + im * im); mn = std::min(mn, m); mx = std::max(mx, m); }
        }
        std::printf("\nHilbert at 200 Hz: magnitude ripple %.3f .. %.3f\n", mn, mx);
        h.reset(); mn = 1e9f; mx = 0;
        for (int i = 0; i < 44100; ++i)
        {
            float re, im; h.process(std::sin(2 * M_PI * 45.0 * i / SR), re, im);
            if (i > 4410) { float m = std::sqrt(re * re + im * im); mn = std::min(mn, m); mx = std::max(mx, m); }
        }
        std::printf("Hilbert at 45 Hz: magnitude ripple %.3f .. %.3f\n", mn, mx);
    }
    return 0;
}
