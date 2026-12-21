// MPCrumble - a techno rumble generator for the MPC, as an insert effect on the kick's track.
//
// SPDX-License-Identifier: MIT
//
// Signal flow
// -----------
//
//   in L/R ──┬─────────────────────────────────────────────────── dry (Kick level, untouched) ──┐
//            │                                                                                   │
//            ▼ mono                                                                              │
//     Kick detector (low band, adaptive threshold) ──► hit + kick pitch (or a manual note)      │
//            │                                                                                   │
//            ▼  four slots in parallel, each: Module ─► Tone (LP) ─► Offbeat delay ─► Level      │
//     VERB SOG PULS FUND PULL BEAT DRONE KESSEL WALZE DRIFT GRAIN   (Groove: pumped per beat)   │
//            │                                                                                   │
//            ▼  rumble bus                                                                       │
//     Duck (kick or grid trigger, swing, phase, 4 curves) ─► Sub Cut ─► Bass Mono ─► Tilt        │
//     ─► Drive ─► Glue ─► Width ─► Rumble level ─────────────────────────────────────── (+) ◄────┘
//                                                                                         │
//                                                          Limiter (Ceiling, no latency) ─► Output
//
// Live preset changes
// -------------------
// 16 presets live in a table (factory sounds, overwritten by STORE and saved with the project).
// A preset is recalled by the Preset parameter (screen, Q-Link, automation) or by MPCrumble Ctrl, an
// instrument on a MIDI track that turns notes / CCs / program changes into presets (see rumble_bus.h:
// effects get no MIDI on the MPC). "Change At" quantises the switch to the next kick, beat or bar.
// A recall only touches the sound: Output, Kick level, Solo, the detector and tuning settings stay.

#include "mpc_plugin.h"
#include "dsp/math.h"
#include "dsp/smoother.h"
#include "dsp/biquad.h"
#include "dsp/onepole.h"
#include "dsp/tempo.h"

#include "rumble_bus.h"
#include "rumble_dsp.h"

#include <array>
#include <atomic>
#include <cmath>
#include <cstring>

using namespace mpc::dsp;
using rumble::Module;

namespace {

constexpr int kSlots = 4;
constexpr int kPresets = 16;

// Parameter order is permanent once a project exists. Append new parameters at the end.
enum ParamIndex
{
    kOutput = 0,   // dB, final level (parameter 0: harmless when the MPC nudges it)
    kRumble,       // dB, level of the rumble bus
    kKick,         // dB, level of the dry kick
    kSolo,         // rumble only
    kPreset,       // which of the 16 presets is loaded (moving it recalls the preset)
    kChangeAt,     // Now, Kick, Beat, Bar: when a requested preset takes effect
    kLink,         // Off, A..D: which MPCrumble Ctrl link this instance follows
    kSens,         // %, kick detector sensitivity
    kTuneMode,     // Auto (follow the kick's pitch) or Manual
    kTuneNote,     // MIDI note used in Manual mode
    kPitch,        // semitones added to the tuned modules
    kDuckSrc,      // Off, Kick, 1/4, 1/8, 1/16, 1/8T, 1/16T
    kDuckDepth,    // %
    kDuckHold,     // ms at full depth
    kDuckRel,      // ms to recover
    kDuckCurve,    // Exp, Lin, Log, S
    kSwing,        // % (grid triggers only)
    kPhase,        // % of a division (grid triggers only), negative = earlier
    kPump,         // %, depth of the groove pump on slots with Groove on
    kSwell,        // %, shape of the pump: 0 snappy .. 100 smooth
    kMonoFreq,     // Hz, everything below is mono (0 = off)
    kSubCut,       // Hz, high-pass on the rumble bus
    kDrive,        // %, bus saturation
    kTilt,         // dB, tilt EQ around 300 Hz (+ = brighter)
    kWidth,        // %, stereo width of the rumble above Mono
    kGlue,         // %, bus compression
    kCeiling,      // dB, limiter ceiling
    kStore,        // write the current sound into the current preset (springs back)
    kSlot0,        // then 7 parameters per slot
    kNumParams = kSlot0 + kSlots * 7
};
enum SlotParam { sModule = 0, sLevel, sTone, sChar, sTime, sOffbeat, sGroove, kSlotParams };
inline int sp(int slot, int which) { return kSlot0 + slot * kSlotParams + which; }

inline bool isPresetParam(int i)
{
    switch (i)
    {
        case kOutput: case kKick: case kSolo: case kPreset: case kChangeAt: case kLink:
        case kSens: case kTuneMode: case kTuneNote: case kStore:
            return false;
        default:
            return true;
    }
}

const char* kPresetNames[kPresets] = {
    "Roller", "Deep Roll", "Offbeat Pump", "Swell", "Hypno Echo", "Industrial", "Kessel", "Sub Heavy",
    "Reese", "FM Drone", "Grain Fog", "Drift", "Gallop", "Walzwerk", "Dub Space", "Full Stack" };

const char* kNoteNames[12] = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };

} // namespace

class MPCrumble : public mpc::Plugin
{
public:
    static mpc::PluginInfo makeInfo()
    {
        mpc::PluginInfo i;
        i.name = "MPCrumble";
        i.vendor = "transistor2441";
        i.uniqueId = MPC_FOURCC('C', 'J', '1', 'n');   // == "uid" in plugin.json
        i.version = 1000;
        i.isInstrument = false;
        i.numInputs = 2;
        i.numOutputs = 2;
        i.wantsMidi = true;       // the MPC sends effects no MIDI today; if a host does, it is handled
        i.tailSamples = 0;
        return i;
    }

    MPCrumble() : mpc::Plugin(makeInfo())
    {
        using namespace mpc;
        std::vector<std::string> presetChoices(kPresetNames, kPresetNames + kPresets);
        std::vector<std::string> modules(rumble::moduleNames(), rumble::moduleNames() + rumble::kNumModules);

        addParam(floatParam ("out",      "Output",    -24.0f, 12.0f, 0.0f, "dB", 1));
        addParam(floatParam ("rumble",   "Rumble",    -36.0f, 12.0f, 0.0f, "dB", 1));
        addParam(floatParam ("kick",     "Kick",      -36.0f, 6.0f, 0.0f, "dB", 1));
        addParam(boolParam  ("solo",     "Solo",      false));
        addParam(choiceParam("preset",   "Preset",    presetChoices, 0));
        addParam(choiceParam("changeat", "Change At", {"Now", "Kick", "Beat", "Bar"}, 1));
        addParam(choiceParam("link",     "Link",      {"Off", "A", "B", "C", "D"}, 1));
        addParam(floatParam ("sens",     "Sens",      0.0f, 100.0f, 60.0f, "%", 0));
        addParam(choiceParam("tunemode", "Tune",      {"Auto", "Manual"}, 0));
        addParam(intParam   ("tunenote", "Note",      24, 60, 33));
        addParam(intParam   ("pitch",    "Pitch",     -24, 24, 0, "st"));
        addParam(choiceParam("ducksrc",  "Duck Src",  {"Off", "Kick", "1/4", "1/8", "1/16", "1/8T", "1/16T"}, 1));
        addParam(floatParam ("duckdepth","Depth",     0.0f, 100.0f, 85.0f, "%", 0));
        addParam(floatParam ("duckhold", "Hold",      0.0f, 200.0f, 15.0f, "ms", 0));
        addParam(logParam   ("duckrel",  "Release",   10.0f, 1000.0f, 220.0f, "ms", 0));
        addParam(choiceParam("duckcurve","Curve",     {"Exp", "Lin", "Log", "S"}, 0));
        addParam(floatParam ("swing",    "Swing",     0.0f, 75.0f, 0.0f, "%", 0));
        addParam(floatParam ("phase",    "Phase",     -50.0f, 50.0f, 0.0f, "%", 0));
        addParam(floatParam ("pump",     "Pump",      0.0f, 100.0f, 0.0f, "%", 0));
        addParam(floatParam ("swell",    "Swell",     0.0f, 100.0f, 50.0f, "%", 0));
        addParam(floatParam ("monofreq", "Bass Mono", 0.0f, 250.0f, 120.0f, "Hz", 0));
        addParam(floatParam ("subcut",   "Sub Cut",   10.0f, 60.0f, 25.0f, "Hz", 0));
        addParam(floatParam ("drive",    "Drive",     0.0f, 100.0f, 20.0f, "%", 0));
        addParam(floatParam ("tilt",     "Tilt",      -6.0f, 6.0f, 0.0f, "dB", 1));
        addParam(floatParam ("width",    "Width",     0.0f, 150.0f, 100.0f, "%", 0));
        addParam(floatParam ("glue",     "Glue",      0.0f, 100.0f, 0.0f, "%", 0));
        addParam(floatParam ("ceiling",  "Ceiling",   -12.0f, 0.0f, -0.3f, "dB", 1));
        addParam(boolParam  ("store",    "Store",     false));
        for (int s = 0; s < kSlots; ++s)
        {
            char id[16], name[16];
            auto P = [&](const char* i, const char* n) { std::snprintf(id, sizeof id, "s%d_%s", s + 1, i);
                                                         std::snprintf(name, sizeof name, "%d %s", s + 1, n); };
            P("mod", "Module");  addParam(choiceParam(id, name, modules, s == 0 ? rumble::kVerb : rumble::kOff));
            P("level", "Level"); addParam(floatParam(id, name, -36.0f, 6.0f, 0.0f, "dB", 1));
            P("tone", "Tone");   addParam(logParam(id, name, 40.0f, 2000.0f, 300.0f, "Hz", 0));
            P("char", "Char");   addParam(floatParam(id, name, 0.0f, 100.0f, 40.0f, "", 0));   // text from formatValue
            P("time", "Time");   addParam(floatParam(id, name, 0.0f, 100.0f, 50.0f, "", 0));   // text from formatValue
            P("off", "Offbeat"); addParam(floatParam(id, name, 0.0f, 50.0f, 0.0f, "%", 0));
            P("grv", "Groove");  addParam(boolParam(id, name, false));
        }
        if (numParams() != kNumParams) mpc::log("MPCrumble: parameter count mismatch");

        buildFactoryPresets();
        bus_ = mpcrumble::acquireBus();
    }

    // ------------------------------------------------------------------------------------------
    void prepare(double sr, int /*maxBlock*/) override
    {
        sr_ = (float)sr;
        det_.prepare(sr);
        for (auto& s : slots_) s.prepare(sr);
        rumbleGain_.setTime(20.0f, sr); kickGain_.setTime(20.0f, sr); outGain_.setTime(20.0f, sr);
        duckSmooth_ = onePoleCoeff(1.5f, sr);
        limRelease_ = onePoleCoeff(60.0f, sr);
        glueAtk_ = onePoleCoeff(10.0f, sr); glueRel_ = onePoleCoeff(160.0f, sr);
        lastMono_ = -1.0f; lastSubCut_ = -1.0f; lastTilt_ = 999.0f;
    }

    void reset() override
    {
        // After a state load the extra state (the preset table) is waiting in the staging copy.
        if (stagedValid_.exchange(false, std::memory_order_acq_rel))
            std::memcpy(table_, staged_, sizeof(table_));
        det_.reset();
        for (auto& s : slots_) s.reset();
        for (auto& b : subCut_) b.reset();
        for (auto& b : xLp_) b.reset();
        for (auto& b : xHp_) b.reset();
        tiltLo_.reset(); tiltHi_.reset(); tiltLoR_.reset(); tiltHiR_.reset();
        duckEnv_ = 1.0f; duckGain_ = 1.0f; duckT_ = 1e9f; limGain_ = 1.0f; glueEnv_ = 0.0f; glueGain_ = 1.0f;
        prevGridPos_ = -1.0; tunedHz_ = 55.0f;
        rumbleGain_.snap(dbToGain(get(kRumble))); kickGain_.snap(dbToGain(get(kKick)));
        outGain_.snap(dbToGain(get(kOutput)));
        // The parameters just loaded are the truth: remember them without recalling anything.
        lastPresetParam_ = getInt(kPreset);
        pendingPreset_ = -1;
        lastLink_ = getInt(kLink);
        if (lastLink_ > 0) busSeq_ = mpcrumble::currentSeq(bus_, lastLink_ - 1);
    }

    // ------------------------------------------------------------------------------------------
    void process(mpc::ProcessContext& ctx) override
    {
        const mpc::Transport& tr = ctx.transport;
        const float bpm = safeBpm(tr.tempoValid ? tr.bpm : 120.0);
        const float beatSamples = 60.0f / bpm * sr_;
        const bool grid = tr.valid && tr.playing && tr.ppqValid;

        // ----- preset requests: Preset parameter, MPCrumble Ctrl, or MIDI if the host sends any ------
        handleRequests(ctx);
        if (getBool(kStore)) { storeCurrent(getInt(kPreset)); set(kStore, 0.0f); }

        // quantised recall: Now, or at the start of the block after a kick / beat / bar boundary
        if (pendingPreset_ >= 0)
        {
            const int mode = getInt(kChangeAt);
            bool now = mode == 0 || (!grid && mode >= 2) || (mode == 1 && blocksWaiting_ > (int)(2.0f * sr_ / 64.0f));
            if (!now && mode == 1 && hitLastBlock_) now = true;
            if (!now && mode >= 2 && grid)
            {
                const double unit = mode == 2 ? 1.0 : (double)tr.timeSigNumerator * 4.0 / (double)tr.timeSigDenominator;
                const double origin = mode == 2 ? 0.0 : tr.barStartPpq;
                const double endPpq = tr.ppqPos + (double)ctx.numFrames * bpm / 60.0 / sr_;
                const double a = std::floor((tr.ppqPos - origin) / unit), b = std::floor((endPpq - origin) / unit);
                if (b > a || std::fabs(std::fmod(tr.ppqPos - origin, unit)) < 1e-6) now = true;
            }
            if (now) { applyPreset(pendingPreset_); pendingPreset_ = -1; blocksWaiting_ = 0; }
            else blocksWaiting_ += ctx.numFrames / 64 + 1;
        }

        // ----- per block: settings ------------------------------------------------------------
        det_.setSensitivity(get(kSens) * 0.01f);
        const bool manual = getInt(kTuneMode) == 1;
        const float pitchRatio = semitonesToRatio((float)getInt(kPitch));
        const float manualHz = midiToHz((float)getInt(kTuneNote));
        for (int s = 0; s < kSlots; ++s)
        {
            rumble::SlotSettings st;
            st.module = getInt(sp(s, sModule));
            const float lv = get(sp(s, sLevel));
            st.level = lv <= -35.9f ? 0.0f : dbToGain(lv);
            st.toneHz = get(sp(s, sTone));
            st.chr = get(sp(s, sChar)) * 0.01f;
            st.time = get(sp(s, sTime)) * 0.01f;
            st.offbeat = get(sp(s, sOffbeat)) * 0.01f;
            st.groove = getBool(sp(s, sGroove));
            slots_[s].setBlock(st, beatSamples);
        }
        const float rv = get(kRumble), kv = get(kKick);
        rumbleGain_.setTarget(rv <= -35.9f ? 0.0f : dbToGain(rv));
        kickGain_.setTarget(getBool(kSolo) || kv <= -35.9f ? 0.0f : dbToGain(kv));
        outGain_.setTarget(dbToGain(get(kOutput)));

        const int duckSrc = getInt(kDuckSrc);
        const float duckDepth = get(kDuckDepth) * 0.01f;
        const float holdS = get(kDuckHold) * 0.001f * sr_;
        const float relS = std::fmax(1.0f, get(kDuckRel) * 0.001f * sr_);
        const int curve = getInt(kDuckCurve);
        static const double kGridBeats[7] = { 0, 0, 1.0, 0.5, 0.25, 1.0 / 3.0, 1.0 / 6.0 };
        const bool gridDuck = duckSrc >= 2 && grid;
        const double divBeats = kGridBeats[clamp(duckSrc, 0, 6)];
        const double swing = get(kSwing) * 0.01;
        const double phase = get(kPhase) * 0.01;
        const float pumpDepth = get(kPump) * 0.01f;
        const float swellK = 1.0f + 6.0f * (1.0f - get(kSwell) * 0.01f);

        updateMasterFilters();
        const float drive = get(kDrive) * 0.01f;
        const float driveK = 1.0f + 5.0f * drive;
        const float driveNorm = 1.0f / std::sqrt(driveK);
        const float width = get(kWidth) * 0.01f;
        const float glue = get(kGlue) * 0.01f;
        const float glueThr = dbToGain(-6.0f - 24.0f * glue);
        const float glueMakeup = dbToGain(6.0f * glue);
        const bool monoOn = get(kMonoFreq) >= 20.0f;
        const float ceiling = dbToGain(get(kCeiling));
        const double ppqPerSample = bpm / 60.0 / sr_;
        // grid positions at the start of the block, then advanced by a constant step per sample
        double gridPos = 0.0, gridStep = 0.0;
        if (gridDuck)
        {
            gridPos = std::fmod(tr.ppqPos / divBeats - phase, 2.0);
            if (gridPos < 0.0) gridPos += 2.0;
            gridStep = ppqPerSample / divBeats;
        }
        const double swingAt = 1.0 + swing * 0.5;
        const float beatPh0 = (float)(tr.ppqPos - std::floor(tr.ppqPos));
        const float beatStep = (float)ppqPerSample;
        const bool tiltOn = std::fabs(get(kTilt)) > 0.05f;

        const float* inL = ctx.inputs[0];
        const float* inR = ctx.numInputs > 1 ? ctx.inputs[1] : ctx.inputs[0];
        float* outL = ctx.outputs[0];
        float* outR = ctx.numOutputs > 1 ? ctx.outputs[1] : ctx.outputs[0];

        hitLastBlock_ = false;
        rumble::SampleCtx sc;
        sc.beatSamples = beatSamples;

        for (int i = 0; i < ctx.numFrames; ++i)
        {
            const float dryL = inL[i], dryR = inR[i];   // read first: processing is in place
            sc.x = 0.5f * (dryL + dryR);
            sc.hit = det_.process(sc.x);
            if (sc.hit)
            {
                hitLastBlock_ = true;
                const float base = manual ? manualHz : det_.kickHz();
                tunedHz_ = clamp(base * pitchRatio, 20.0f, 400.0f);
                if (duckSrc == 1 || (duckSrc >= 2 && !grid)) duckT_ = 0.0f;
            }
            sc.tunedHz = tunedHz_;

            // grid: duck triggers (with swing and phase) and the groove pump's position in the beat
            float pump = 1.0f;
            if (grid)
            {
                if (gridDuck)
                {
                    // position inside a pair of divisions (0..2); the second trigger of the pair is swung
                    double pos = gridPos + (double)i * gridStep;
                    if (pos >= 2.0) pos -= 2.0 * std::floor(pos * 0.5);
                    if (prevGridPos_ >= 0.0 && (pos < prevGridPos_ || (prevGridPos_ < swingAt && pos >= swingAt)))
                        duckT_ = 0.0f;
                    prevGridPos_ = pos;
                }
                if (pumpDepth > 0.0f)
                {
                    float ph = beatPh0 + (float)i * beatStep;
                    ph -= (float)(int)ph;
                    pump = 1.0f - pumpDepth * powApprox(1.0f - ph, swellK);
                }
            }

            // the slots
            float busL = 0.0f, busR = 0.0f;
            for (auto& s : slots_) { float l, r; s.process(sc, pump, l, r); busL += l; busR += r; }

            // duck: full depth for Hold, then back up over Release with the chosen curve
            float duckTarget = 1.0f;
            if (duckSrc != 0 && duckT_ < holdS + relS)
            {
                const float t = duckT_ < holdS ? 0.0f : (duckT_ - holdS) / relS;
                duckTarget = 1.0f - duckDepth * (1.0f - curveAt(curve, t));
                duckT_ += 1.0f;
            }
            duckGain_ += (duckTarget < duckGain_ ? duckSmooth_ : 0.5f) * (duckTarget - duckGain_);
            busL *= duckGain_; busR *= duckGain_;

            // master: sub cut, bass mono, tilt, drive, glue, width
            busL = subCut_[0].process(busL); busR = subCut_[1].process(busR);
            if (monoOn)
            {
                const float lowL = xLp_[1].process(xLp_[0].process(busL));
                const float lowR = xLp_[3].process(xLp_[2].process(busR));
                const float hiL = xHp_[1].process(xHp_[0].process(busL));
                const float hiR = xHp_[3].process(xHp_[2].process(busR));
                const float lowM = 0.5f * (lowL + lowR);
                const float mid = 0.5f * (hiL + hiR), side = 0.5f * (hiL - hiR) * width;
                busL = lowM + mid + side; busR = lowM + mid - side;
            }
            else
            {
                const float mid = 0.5f * (busL + busR), side = 0.5f * (busL - busR) * width;
                busL = mid + side; busR = mid - side;
            }
            if (tiltOn) { busL = tiltHi_.process(tiltLo_.process(busL)); busR = tiltHiR_.process(tiltLoR_.process(busR)); }
            if (drive > 0.001f) { busL = fastTanh(busL * driveK) * driveNorm * 1.25f; busR = fastTanh(busR * driveK) * driveNorm * 1.25f; }
            if (glue > 0.001f)
            {
                const float lvl = std::fmax(std::fabs(busL), std::fabs(busR));
                glueEnv_ += (lvl > glueEnv_ ? glueAtk_ : glueRel_) * (lvl - glueEnv_);
                if ((i & 15) == 0)   // gain computer at control rate: 2:1 above the threshold
                    glueGain_ = glueEnv_ > glueThr ? std::sqrt(glueThr / glueEnv_) : 1.0f;
                busL *= glueGain_ * glueMakeup; busR *= glueGain_ * glueMakeup;
            }
            const float rg = rumbleGain_.process(), kg = kickGain_.process(), og = outGain_.process();
            float oL = dryL * kg + busL * rg;
            float oR = dryR * kg + busR * rg;

            // limiter: instant attack, 60 ms release, gain exactly 1 below the ceiling
            const float peak = std::fmax(std::fabs(oL), std::fabs(oR));
            const float want = peak > ceiling ? ceiling / peak : 1.0f;
            limGain_ = want < limGain_ ? want : limGain_ + limRelease_ * (want - limGain_);
            oL = clamp(oL * limGain_, -ceiling, ceiling) * og;
            oR = clamp(oR * limGain_, -ceiling, ceiling) * og;
            outL[i] = sanitize(oL); outR[i] = sanitize(oR);
        }
    }

    // ------------------------------------------------------------------------------------------
    // The preset table is saved with the project (after the parameters, which the framework saves).
    void saveExtraState(std::vector<uint8_t>& out) override
    {
        const uint32_t hdr[3] = { 0x524D4254u /* RMBT */, 1u, (uint32_t)kNumParams };
        out.resize(sizeof(hdr) + sizeof(table_));
        std::memcpy(out.data(), hdr, sizeof(hdr));
        std::memcpy(out.data() + sizeof(hdr), table_, sizeof(table_));
    }
    void loadExtraState(const uint8_t* data, size_t size) override
    {
        uint32_t hdr[3];
        if (size < sizeof(hdr)) return;
        std::memcpy(hdr, data, sizeof(hdr));
        if (hdr[0] != 0x524D4254u || hdr[1] != 1u) return;
        const int n = (int)hdr[2];
        if (size < sizeof(hdr) + (size_t)kPresets * (size_t)n * sizeof(float)) return;
        // older layouts with fewer parameters: keep the factory values for the new ones
        std::memcpy(staged_, factory_, sizeof(staged_));
        const float* src = reinterpret_cast<const float*>(data + sizeof(hdr));
        for (int p = 0; p < kPresets; ++p)
            for (int k = 0; k < n && k < kNumParams; ++k) staged_[p][k] = src[(size_t)p * (size_t)n + (size_t)k];
        stagedValid_.store(true, std::memory_order_release);
    }

    bool formatValue(int index, float v, std::string& out) override
    {
        char buf[32];
        if (index == kMonoFreq && v < 20.0f) { out = "Off"; return true; }
        if ((index == kRumble || index == kKick) && v <= -35.9f) { out = "-inf"; return true; }
        if (index == kTuneNote)
        {
            const int n = (int)std::lround(v);
            std::snprintf(buf, sizeof buf, "%s%d %.0fHz", kNoteNames[n % 12], n / 12 - 1, (double)midiToHz((float)n));
            out = buf; return true;
        }
        if (index >= kSlot0)
        {
            const int slot = (index - kSlot0) / kSlotParams, which = (index - kSlot0) % kSlotParams;
            const int m = getInt(sp(slot, sModule));
            if (which == sLevel && v <= -35.9f) { out = "-inf"; return true; }
            if (which == sTime)
            {
                const float t = v * 0.01f; const char* name = nullptr;
                switch (m)
                {
                    case rumble::kVerb: std::snprintf(buf, sizeof buf, "%.1fs", (double)rumble::verbT60(t)); break;
                    case rumble::kSog: std::snprintf(buf, sizeof buf, "%.2fb", (double)rumble::sogBeats(t)); break;
                    case rumble::kPuls: rumble::pulsDivision(t, &name); out = name; return true;
                    case rumble::kPull: rumble::pullLength(t, &name); out = name; return true;
                    case rumble::kDrone: if (t > 0.98f) { out = "Hold"; return true; }
                        std::snprintf(buf, sizeof buf, "%.0fms", (double)(rumble::decaySeconds(t) * 1600.0f)); break;
                    case rumble::kFund: case rumble::kBeat: case rumble::kWalze:
                        std::snprintf(buf, sizeof buf, "%.0fms", (double)(rumble::decaySeconds(t) * 1000.0f)); break;
                    case rumble::kKessel: std::snprintf(buf, sizeof buf, "fb %.0f%%", (double)(50.0f + 60.0f * t)); break;
                    case rumble::kDrift: std::snprintf(buf, sizeof buf, "fb %.0f%%", (double)(88.0f * t)); break;
                    case rumble::kGrain: std::snprintf(buf, sizeof buf, "%.0fms", (double)rumble::grainMs(t)); break;
                    default: std::snprintf(buf, sizeof buf, "%.0f%%", (double)v); break;
                }
                out = buf; return true;
            }
            if (which == sChar)
            {
                const float c = v * 0.01f;
                switch (m)
                {
                    case rumble::kDrift: std::snprintf(buf, sizeof buf, "%.1fHz", (double)rumble::driftHz(c)); break;
                    case rumble::kGrain: std::snprintf(buf, sizeof buf, "+-%.1fst", (double)(12.0f * c)); break;
                    case rumble::kBeat: std::snprintf(buf, sizeof buf, c > 0.6f ? "Reese %.0f" : "%.0f%%", (double)v); break;
                    default: std::snprintf(buf, sizeof buf, "%.0f%%", (double)v); break;
                }
                out = buf; return true;
            }
        }
        return false;
    }

private:
    // ----- presets -------------------------------------------------------------------------------
    struct SlotDef { int module; float level, tone, chr, time, off; bool grv; };
    struct Def
    {
        SlotDef s[kSlots];
        float rumble = 0, duckSrc = 1, depth = 85, hold = 15, rel = 220, curve = 0, swing = 0, phase = 0;
        float pump = 0, swell = 50, mono = 120, subcut = 25, drive = 20, tilt = 0, width = 100, glue = 0, pitch = 0;
    };

    void buildFactoryPresets()
    {
        using namespace rumble;
        const SlotDef off = { kOff, 0, 300, 40, 50, 0, false };
        auto D = [&](std::initializer_list<SlotDef> slots) { Def d; for (auto& x : d.s) x = off;
                                                              int k = 0; for (auto& x : slots) d.s[k++] = x; return d; };
        Def defs[kPresets];
        //                 module   level  tone  char  time  off  grv
        defs[0] = D({ { kVerb,   0,  280,  35, 45, 0, false }, { kFund, -9, 200, 20, 30, 0, false } });
        defs[1] = D({ { kVerb,   0,  200,  25, 70, 0, false }, { kPull, -8, 160, 40, 40, 0, false } });
        defs[1].rel = 320; defs[1].drive = 10;
        defs[2] = D({ { kPuls,   0,  350,  45, 40, 0, true }, { kVerb, -5, 260, 30, 40, 0, false } });
        defs[2].pump = 60; defs[2].swell = 30; defs[2].duckSrc = 2; defs[2].rel = 260;
        defs[3] = D({ { kSog,    0,  300,  40, 45, 0, false }, { kFund, -10, 180, 10, 25, 0, false } });
        defs[3].depth = 100; defs[3].rel = 60;
        defs[4] = D({ { kPuls,   0,  420,  60, 60, 0, false }, { kKessel, -8, 300, 30, 45, 0, false } });
        defs[4].rel = 180;
        defs[5] = D({ { kWalze,  0,  600,  70, 45, 0, false }, { kVerb, -4, 400, 80, 35, 0, false } });
        defs[5].drive = 60; defs[5].tilt = 2; defs[5].glue = 30;
        defs[6] = D({ { kKessel, 0,  350,  45, 78, 0, false } });
        defs[6].rel = 260;
        defs[7] = D({ { kFund,   0,  160,  30, 55, 0, false }, { kPull, -4, 140, 50, 40, 0, false } });
        defs[7].mono = 150; defs[7].drive = 10;
        defs[8] = D({ { kBeat,   0,  320,  80, 60, 0, false }, { kVerb, -9, 220, 30, 40, 0, false } });
        defs[9] = D({ { kDrone,  0,  300,  45, 65, 0, false }, { kVerb, -8, 240, 30, 40, 0, false } });
        defs[10] = D({ { kGrain, 0,  450,  35, 45, 0, false }, { kVerb, -4, 240, 30, 55, 0, false } });
        defs[10].width = 130;
        defs[11] = D({ { kDrift, 0,  380,  30, 55, 0, false }, { kVerb, -5, 250, 30, 45, 0, false } });
        defs[11].width = 130;
        defs[12] = D({ { kPuls,  0,  380,  50, 20, 0, false }, { kVerb, -6, 260, 35, 35, 0, false } });
        defs[12].duckSrc = 5; defs[12].depth = 75; defs[12].rel = 120; defs[12].curve = 3;
        defs[13] = D({ { kWalze, 0,  500,  60, 60, 0, true }, { kKessel, -6, 320, 50, 60, 0, false } });
        defs[13].pump = 40; defs[13].drive = 45;
        defs[14] = D({ { kVerb,  0,  180,  15, 85, 0, false }, { kPuls, -6, 220, 30, 100, 0, false } });
        defs[14].rel = 380; defs[14].curve = 2; defs[14].drive = 5;
        defs[15] = D({ { kVerb, -2,  280,  40, 50, 0, false }, { kFund, -10, 180, 20, 30, 0, false },
                       { kPuls, -6,  350,  45, 40, 0, true }, { kSog, -6, 300, 40, 45, 0, false } });
        defs[15].pump = 40; defs[15].glue = 25;

        for (int p = 0; p < kPresets; ++p)
        {
            std::vector<float> v((size_t)numParams());
            for (int i = 0; i < numParams(); ++i) v[(size_t)i] = param(i).def;
            const Def& d = defs[p];
            v[kRumble] = d.rumble; v[kPreset] = (float)p; v[kPitch] = d.pitch;
            v[kDuckSrc] = d.duckSrc; v[kDuckDepth] = d.depth; v[kDuckHold] = d.hold; v[kDuckRel] = d.rel;
            v[kDuckCurve] = d.curve; v[kSwing] = d.swing; v[kPhase] = d.phase; v[kPump] = d.pump; v[kSwell] = d.swell;
            v[kMonoFreq] = d.mono; v[kSubCut] = d.subcut; v[kDrive] = d.drive; v[kTilt] = d.tilt;
            v[kWidth] = d.width; v[kGlue] = d.glue;
            for (int s = 0; s < kSlots; ++s)
            {
                const SlotDef& x = d.s[s];
                v[(size_t)sp(s, sModule)] = (float)x.module; v[(size_t)sp(s, sLevel)] = x.level;
                v[(size_t)sp(s, sTone)] = x.tone; v[(size_t)sp(s, sChar)] = x.chr; v[(size_t)sp(s, sTime)] = x.time;
                v[(size_t)sp(s, sOffbeat)] = x.off; v[(size_t)sp(s, sGroove)] = x.grv ? 1.0f : 0.0f;
            }
            for (int i = 0; i < kNumParams; ++i) factory_[p][i] = table_[p][i] = v[(size_t)i];
            addProgram(kPresetNames[p], std::move(v));
        }
        // the parameters start as preset 0
        for (int i = 0; i < kNumParams; ++i) if (isPresetParam(i)) set(i, table_[0][i]);
    }

    void handleRequests(const mpc::ProcessContext& ctx)
    {
        // 1. the Preset parameter moved (screen, Q-Link, automation)
        const int p = getInt(kPreset);
        if (p != lastPresetParam_) { lastPresetParam_ = p; pendingPreset_ = p; blocksWaiting_ = 0; }

        // 2. MPCrumble Ctrl, on this instance's link
        const int link = getInt(kLink);
        if (link != lastLink_) { lastLink_ = link; if (link > 0) busSeq_ = mpcrumble::currentSeq(bus_, link - 1); }
        int posted = -1;
        if (link > 0 && mpcrumble::pollPreset(bus_, link - 1, busSeq_, posted)) request(posted);

        // 3. MIDI, if a host ever delivers it to an effect: notes 36..51 and program changes
        for (int e = 0; e < ctx.numMidiEvents; ++e)
        {
            const mpc::MidiEvent& ev = ctx.midi[e];
            if (ev.isProgramChange()) request(ev.data[1] % kPresets);
            else if (ev.isNoteOn() && ev.note() >= 36 && ev.note() < 36 + kPresets) request(ev.note() - 36);
        }
    }

    void request(int preset)
    {
        if (preset < 0 || preset >= kPresets) return;
        pendingPreset_ = preset; blocksWaiting_ = 0;
        lastPresetParam_ = preset;
        set(kPreset, (float)preset);   // the screen shows the preset that is coming
    }

    void applyPreset(int p)
    {
        for (int i = 0; i < kNumParams; ++i)
            if (isPresetParam(i)) set(i, table_[p][i]);
    }

    void storeCurrent(int p)
    {
        if (p < 0 || p >= kPresets) return;
        for (int i = 0; i < kNumParams; ++i) table_[p][i] = get(i);
        table_[p][kPreset] = (float)p;
    }

    // ----- master helpers ------------------------------------------------------------------------
    void updateMasterFilters()
    {
        const float mono = get(kMonoFreq), sub = get(kSubCut), tilt = get(kTilt);
        if (mono != lastMono_ && mono >= 20.0f)
        {
            const BiquadCoeffs lp = BiquadCoeffs::lowpass(sr_, mono, 0.7071f), hp = BiquadCoeffs::highpass(sr_, mono, 0.7071f);
            for (auto& b : xLp_) b.setCoeffs(lp);
            for (auto& b : xHp_) b.setCoeffs(hp);
        }
        lastMono_ = mono;
        if (sub != lastSubCut_) { const auto c = BiquadCoeffs::highpass(sr_, sub, 0.7071f); subCut_[0].setCoeffs(c); subCut_[1].setCoeffs(c); }
        lastSubCut_ = sub;
        if (tilt != lastTilt_)
        {
            const auto lo = BiquadCoeffs::lowShelf(sr_, 300.0f, 0.7071f, -0.5f * tilt);
            const auto hi = BiquadCoeffs::highShelf(sr_, 300.0f, 0.7071f, 0.5f * tilt);
            tiltLo_.setCoeffs(lo); tiltLoR_.setCoeffs(lo); tiltHi_.setCoeffs(hi); tiltHiR_.setCoeffs(hi);
        }
        lastTilt_ = tilt;
    }

    // recovery curves, t 0..1 -> 0..1
    static float curveAt(int curve, float t)
    {
        t = clamp(t, 0.0f, 1.0f);
        switch (curve)
        {
            case 0: { const float u = 1.0f - t; return 1.0f - u * u * u; }       // Exp-like: fast, then settles
            case 1: return t;                                                   // Lin
            case 2: return t * t * t;                                           // Log-like: slow, then fast
            default: return t * t * (3.0f - 2.0f * t);                          // S
        }
    }
    // x^k for x in 0..1 without libm per sample: k is 1..7, interpolated between integer powers
    static float powApprox(float x, float k)
    {
        x = clamp(x, 0.0f, 1.0f);
        const int ki = (int)k; const float f = k - (float)ki;
        float p = 1.0f; for (int i = 0; i < ki; ++i) p *= x;
        return p * (1.0f - f + f * x);
    }

    float sr_ = 44100.0f;
    rumble::KickDetector det_;
    rumble::Slot slots_[kSlots];
    Biquad subCut_[2], xLp_[4], xHp_[4], tiltLo_, tiltHi_, tiltLoR_, tiltHiR_;
    Smoother rumbleGain_, kickGain_, outGain_;
    float duckSmooth_ = 0, duckGain_ = 1, duckEnv_ = 1, duckT_ = 1e9f;
    float limRelease_ = 0, limGain_ = 1;
    float glueAtk_ = 0, glueRel_ = 0, glueEnv_ = 0, glueGain_ = 1;
    float lastMono_ = -1, lastSubCut_ = -1, lastTilt_ = 999;
    double prevGridPos_ = -1.0;
    float tunedHz_ = 55.0f;
    bool hitLastBlock_ = false;

    float table_[kPresets][kNumParams] = {};
    float factory_[kPresets][kNumParams] = {};
    float staged_[kPresets][kNumParams] = {};
    std::atomic<bool> stagedValid_{false};

    int lastPresetParam_ = 0, pendingPreset_ = -1, blocksWaiting_ = 0;
    mpcrumble::Bus* bus_ = nullptr;
    int lastLink_ = 0;
    uint32_t busSeq_ = 0;
};

MPC_PLUGIN_ENTRY(MPCrumble)
