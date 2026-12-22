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
//     VERB SOG PULS FUND PULL BEAT DRONE KESSEL WALZE DRIFT GRAIN GATE ROLL REVERSE TAPE           │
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
constexpr int kExtras = 40;    // browser-only factory sounds (.xpl), not in the live bank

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
    kRestore = kSlot0 + kSlots * 7,   // v1.1: put the factory sound back into the current preset (springs back)
    kSound,        // v1.4: browse all factory sounds by category (loads the sound, keeps the slot)
    kNumParams
};
enum SlotParam { sModule = 0, sLevel, sTone, sChar, sTime, sOffbeat, sGroove, kSlotParams };
inline int sp(int slot, int which) { return kSlot0 + slot * kSlotParams + which; }

inline bool isPresetParam(int i)
{
    switch (i)
    {
        case kOutput: case kKick: case kSolo: case kPreset: case kChangeAt: case kLink:
        case kSens: case kTuneMode: case kTuneNote: case kStore: case kRestore: case kSound:
            return false;
        default:
            return true;
    }
}

// What a program change from the MPC's preset menu leaves alone: the levels, the live controls and the slot.
inline bool isPerformanceParam(int i)
{
    switch (i)
    {
        case kOutput: case kKick: case kSolo: case kPreset: case kChangeAt: case kLink:
        case kSens: case kTuneMode: case kTuneNote:
            return true;
        default:
            return false;
    }
}

const char* kPresetNames[kPresets] = {
    "Roller", "Deep Roll", "Offbeat Pump", "Swell", "Hypno Echo", "Industrial", "Kessel", "Sub Heavy",
    "Reese", "FM Drone", "Grain Fog", "Drift", "Gallop", "Walzwerk", "Dub Space", "Full Stack" };

// Factory folders, by musical use (the MPC's preset browser shows them as folders).
[[maybe_unused]] const char* kPresetFolders[kPresets] = {
    "Driving", "Deep", "Groove", "Deep", "Hypnotic", "Industrial", "Hypnotic", "Driving",
    "Industrial", "Texture", "Texture", "Hypnotic", "Groove", "Industrial", "Deep", "Driving" };
[[maybe_unused]] const char* kExtraNames[kExtras] = {   // used by presets.json generation (tests/harness.cpp)
    "Warehouse", "Berghain Low", "Acid Rumble", "Tribal Roll", "Shuffle", "Sub Pulse", "Octave Stack", "Bell Drone",
    "Reese Roller", "Hypno Kessel", "Dust Cloud", "Barber Pole", "Shredder", "Underwater", "Reverse Wash", "Peak Time",
    "Gated Room", "Chopped Wash", "Rolling Low", "Octave Roller", "Acid Line", "Backwards", "Dub Tape", "Worn Tape",
    "Fog Bank", "Tape Space", "Spiral", "Loop Machine", "Pulse Field", "Steamroller", "Floor Filler", "Engine Room",
    "Grinder", "Rust", "Concrete", "Triplet Pump", "Skipping Stone", "Fifth Roller", "Minor Groove", "Glass Cloud" };
[[maybe_unused]] const char* kExtraFolders[kExtras] = {
    "Driving", "Driving", "Bassline", "Groove", "Groove", "Driving", "Hypnotic", "Texture",
    "Industrial", "Hypnotic", "Texture", "Hypnotic", "Industrial", "Deep", "Deep", "Driving",
    "Groove", "Groove", "Bassline", "Bassline", "Bassline", "Deep", "Deep", "Industrial",
    "Deep", "Deep", "Hypnotic", "Hypnotic", "Hypnotic", "Driving", "Driving", "Driving",
    "Industrial", "Industrial", "Industrial", "Groove", "Groove", "Bassline", "Bassline", "Texture" };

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
        i.version = 1500;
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
        std::vector<std::string> presetChoices;
        for (int p = 0; p < kPresets; ++p) presetChoices.push_back(std::to_string(p + 1) + " " + kPresetNames[p]);
        std::vector<std::string> modules(rumble::moduleNames(), rumble::moduleNames() + rumble::kNumModules);

        addParam(floatParam ("out",      "Output",    -36.0f, 12.0f, 0.0f, "dB", 1));   // v1.3: -36..+12 like Rumble and Kick
        addParam(floatParam ("rumble",   "Rumble",    -36.0f, 12.0f, 0.0f, "dB", 1));
        addParam(floatParam ("kick",     "Kick",      -36.0f, 12.0f, 0.0f, "dB", 1));   // v1.3: was -36..+6
        addParam(boolParam  ("solo",     "Solo",      false));
        addParam(choiceParam("preset",   "Slot",      presetChoices, 0));   // id stays "preset"; shown as Slot since v1.4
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
        addParam(boolParam("restore", "Restore", false));
        buildSoundList();
        {
            std::vector<std::string> names;
            for (int k = 0; k < kSounds; ++k) names.push_back(soundLabel(k));
            addParam(choiceParam("sound", "Sound", names, 0));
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
        // A program picked in the MPC's preset menu sets every parameter; put back the ones a sound should not
        // touch (levels, live controls, slot). A project or preset load (it carries our extra state) is not that.
        const bool stateLoaded = stateLoaded_.exchange(false, std::memory_order_acq_rel);
        if (!stateLoaded && perfValid_ && currentProgram() != lastProgram_)
            for (int i = 0; i < kNumParams; ++i) if (isPerformanceParam(i)) set(i, perf_[i]);
        lastProgram_ = currentProgram();
        lastSound_ = getInt(kSound); pendingSound_ = -1;
        det_.reset();
        for (auto& s : slots_) s.reset();
        for (auto& b : subCut_) b.reset();
        for (auto& b : xHp_) b.reset();
        xAp_.reset();
        tiltLo_.reset(); tiltHi_.reset(); tiltLoR_.reset(); tiltHiR_.reset();
        duckEnv_ = 1.0f; duckGain_ = 1.0f; duckT_ = 1e9f; limGain_ = 1.0f; glueEnv_ = 0.0f; glueGain_ = 1.0f;
        prevGridPos_ = -1.0; tunedHz_ = 55.0f;
        rumbleGain_.snap(dbToGain(get(kRumble))); kickGain_.snap(dbToGain(get(kKick)));
        outGain_.snap(get(kOutput) <= -35.9f ? 0.0f : dbToGain(get(kOutput)));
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
        for (int i = 0; i < kNumParams; ++i) if (isPerformanceParam(i)) perf_[i] = get(i);
        perfValid_ = true;
        if (getBool(kStore)) { storeCurrent(getInt(kPreset)); set(kStore, 0.0f); }
        if (getBool(kRestore)) { restoreFactory(getInt(kPreset)); set(kRestore, 0.0f); }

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
        if (pendingSound_ >= 0 && pendingPreset_ < 0)
        {
            const int mode = getInt(kChangeAt);
            bool now = mode == 0 || (!grid && mode >= 2) || (mode == 1 && (hitLastBlock_ || soundWaiting_ > (int)(2.0f * sr_ / 64.0f)));
            if (!now && mode >= 2 && grid)
            {
                const double unit = mode == 2 ? 1.0 : (double)tr.timeSigNumerator * 4.0 / (double)tr.timeSigDenominator;
                const double origin = mode == 2 ? 0.0 : tr.barStartPpq;
                const double endPpq = tr.ppqPos + (double)ctx.numFrames * bpm / 60.0 / sr_;
                if (std::floor((endPpq - origin) / unit) > std::floor((tr.ppqPos - origin) / unit)) now = true;
            }
            if (now) { applySound(pendingSound_); pendingSound_ = -1; soundWaiting_ = 0; }
            else soundWaiting_ += ctx.numFrames / 64 + 1;
        }

        // ----- per block: settings ------------------------------------------------------------
        det_.setSensitivity(get(kSens) * 0.01f);
        const bool manual = getInt(kTuneMode) == 1;
        if (getInt(kPitch) != lastPitch_) { lastPitch_ = getInt(kPitch); pitchRatio_ = semitonesToRatio((float)lastPitch_); }
        if (getInt(kTuneNote) != lastNote_) { lastNote_ = getInt(kTuneNote); manualHz_ = midiToHz((float)lastNote_); }
        const float pitchRatio = pitchRatio_, manualHz = manualHz_;
        for (int s = 0; s < kSlots; ++s)
        {
            rumble::SlotSettings st;
            st.module = getInt(sp(s, sModule));
            const float lv = get(sp(s, sLevel));
            st.level = cachedDb(6 + s, lv);
            st.toneHz = get(sp(s, sTone));
            st.chr = get(sp(s, sChar)) * 0.01f;
            st.time = get(sp(s, sTime)) * 0.01f;
            st.offbeat = get(sp(s, sOffbeat)) * 0.01f;
            st.groove = getBool(sp(s, sGroove));
            slots_[s].setBlock(st, beatSamples);
        }
        rumbleGain_.setTarget(cachedDb(0, get(kRumble)));
        kickGain_.setTarget(getBool(kSolo) ? 0.0f : cachedDb(1, get(kKick)));
        outGain_.setTarget(cachedDb(2, get(kOutput)));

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
        const float glueThr = cachedDb(3, -6.0f - 24.0f * glue);
        const float glueMakeup = cachedDb(4, 6.0f * glue);
        const bool monoOn = get(kMonoFreq) >= 20.0f;
        const float ceiling = cachedDb(5, get(kCeiling));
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
        // the bar position in 16ths for GATE and ROLL: from the transport, or from a clock locked to the kicks
        double pos16 = grid ? std::fmod(tr.ppqPos, 4.0) * 4.0 : freeClock_ * 4.0;
        if (pos16 < 0.0) pos16 += 16.0;
        const double step16 = grid ? ppqPerSample * 4.0 : 4.0 / (double)beatSamples;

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
                if (!grid) { freeClock_ = std::round(freeClock_); pos16 = std::fmod(freeClock_, 4.0) * 4.0; }
            }
            sc.tunedHz = tunedHz_;
            sc.pos16 = (float)pos16;
            pos16 += step16;
            if (pos16 >= 16.0) pos16 -= 16.0;
            if (!grid) { freeClock_ += 1.0 / (double)beatSamples; if (freeClock_ >= 4096.0) freeClock_ -= 4096.0; }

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

            // master in mid/side, the same result as v1.0's LR4 crossover on L and R with 5 filters instead of 10:
            // sub cut on mid and side; bass mono = the side high-passed (LR4); the mid goes through the
            // 2nd-order allpass that an LR4 low + high sum amounts to, so the waveform (and the drive) is unchanged
            {
                float mid = subCut_[0].process(0.5f * (busL + busR));
                float side = subCut_[1].process(0.5f * (busL - busR));
                if (monoOn) { mid = xAp_.process(mid); side = xHp_[1].process(xHp_[0].process(side)); }
                side *= width;
                busL = mid + side; busR = mid - side;
            }
            if (tiltOn) { busL = tiltHi_.process(tiltLo_.process(busL)); busR = tiltHiR_.process(tiltLoR_.process(busR)); }
            if (drive > 0.001f) { busL = fastTanh(busL * driveK) * driveNorm * 1.25f; busR = fastTanh(busR * driveK) * driveNorm * 1.25f; }
            if (glue > 0.001f)
            {
                const float bl = std::fabs(busL), br = std::fabs(busR);
                const float lvl = bl > br ? bl : br;
                glueEnv_ += (lvl > glueEnv_ ? glueAtk_ : glueRel_) * (lvl - glueEnv_);
                if ((i & 15) == 0)   // gain computer at control rate: 2:1 above the threshold
                    glueGain_ = glueEnv_ > glueThr ? std::sqrt(glueThr / glueEnv_) : 1.0f;
                busL *= glueGain_ * glueMakeup; busR *= glueGain_ * glueMakeup;
            }
            const float rg = rumbleGain_.process(), kg = kickGain_.process(), og = outGain_.process();
            float oL = dryL * kg + busL * rg;
            float oR = dryR * kg + busR * rg;

            // limiter: instant attack, 60 ms release, gain exactly 1 below the ceiling
            const float aL = std::fabs(oL), aR = std::fabs(oR);
            const float peak = aL > aR ? aL : aR;
            const float want = peak > ceiling ? ceiling / peak : 1.0f;
            limGain_ = want < limGain_ ? want : limGain_ + limRelease_ * (want - limGain_);
            oL = clamp(oL * limGain_, -ceiling, ceiling) * og;
            oR = clamp(oR * limGain_, -ceiling, ceiling) * og;
            outL[i] = sanitize(oL); outR[i] = sanitize(oR);
        }
    }

    // ------------------------------------------------------------------------------------------
    // The live bank (16 presets) is saved after the parameters, which the framework saves. That state is what the
    // MPC writes into a project and into a user preset (.xpl) saved from the MPC's own preset menu.
    //
    // Layout v2: 'RMBT', 2, number of parameters, flags, then the table. Flag bit 0 = the bank differs from the
    // factory bank. Loading a state whose bank is the factory one (a factory .xpl, or anything saved before the
    // player stored a sound) leaves the current bank alone, so browsing factory presets never wipes the bank.
    // v1 (MPCrumble 1.0) had no flags: its bank is always loaded.
    void saveExtraState(std::vector<uint8_t>& out) override
    {
        const uint32_t modified = std::memcmp(table_, factory_, sizeof(table_)) != 0 ? 1u : 0u;
        const uint32_t hdr[4] = { 0x524D4254u /* RMBT */, 2u, (uint32_t)kNumParams, modified };
        out.resize(sizeof(hdr) + sizeof(table_));
        std::memcpy(out.data(), hdr, sizeof(hdr));
        std::memcpy(out.data() + sizeof(hdr), table_, sizeof(table_));
    }
    void loadExtraState(const uint8_t* data, size_t size) override
    {
        uint32_t hdr[4] = { 0, 0, 0, 1u };
        stateLoaded_.store(true, std::memory_order_release);
        if (size < 3 * sizeof(uint32_t)) return;
        std::memcpy(hdr, data, 3 * sizeof(uint32_t));
        if (hdr[0] != 0x524D4254u || (hdr[1] != 1u && hdr[1] != 2u)) return;
        size_t headerBytes = 3 * sizeof(uint32_t);
        if (hdr[1] == 2u)
        {
            if (size < 4 * sizeof(uint32_t)) return;
            std::memcpy(&hdr[3], data + headerBytes, sizeof(uint32_t));
            headerBytes += sizeof(uint32_t);
            if ((hdr[3] & 1u) == 0u) return;   // factory bank inside: keep the bank we have
        }
        const int n = (int)hdr[2];
        if (size < headerBytes + (size_t)kPresets * (size_t)n * sizeof(float)) return;
        // older layouts with fewer parameters: keep the factory values for the new ones
        std::memcpy(staged_, factory_, sizeof(staged_));
        const uint8_t* src = data + headerBytes;
        for (int p = 0; p < kPresets; ++p)
            for (int k = 0; k < n && k < kNumParams; ++k)
                std::memcpy(&staged_[p][k], src + ((size_t)p * (size_t)n + (size_t)k) * sizeof(float), sizeof(float));
        stagedValid_.store(true, std::memory_order_release);
    }

    bool formatValue(int index, float v, std::string& out) override
    {
        char buf[32];
        if (index == kMonoFreq && v < 20.0f) { out = "Off"; return true; }
        if ((index == kRumble || index == kKick || index == kOutput) && v <= -35.9f) { out = "-inf"; return true; }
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
                    case rumble::kGate: out = rumble::gatePattern(t).name; return true;
                    case rumble::kRoll: out = rumble::rollPattern(t).name; return true;
                    case rumble::kReverse: std::snprintf(buf, sizeof buf, "%.2fb", (double)rumble::reverseBeats(t)); break;
                    case rumble::kTape: rumble::pulsDivision(t, &name); out = name; return true;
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
                    case rumble::kGate: std::snprintf(buf, sizeof buf, "len %.0f%%", (double)(15.0f + 85.0f * c)); break;
                    case rumble::kRoll: std::snprintf(buf, sizeof buf, "%.0fms", (double)(40.0f + 260.0f * c)); break;
                    case rumble::kReverse: std::snprintf(buf, sizeof buf, "%.1fs", (double)(0.6f + 3.4f * c)); break;
                    case rumble::kTape: std::snprintf(buf, sizeof buf, "wear %.0f", (double)v); break;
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

        // v1.1: 16 more factory sounds. They live only in the MPC's preset browser (.xpl), not in the live bank:
        // load one, then STORE it into a slot. Extra n opens on slot n, the slot STORE would write it to.
        Def ex[kExtras];
        //                    module   level  tone  char  time  off  grv
        ex[0]  = D({ { kVerb,    0,  220,  45, 75, 0, false }, { kFund, -8, 170, 25, 35, 0, false } });      // Warehouse
        ex[0].drive = 35; ex[0].glue = 20; ex[0].rel = 260;
        ex[1]  = D({ { kVerb,    0,  180,  30, 60, 0, false }, { kPull, -6, 150, 35, 34, 0, false } });      // Berghain Low
        ex[1].mono = 150; ex[1].rel = 300;
        ex[2]  = D({ { kPuls,    0,  700,  85, 10, 0, false }, { kBeat, -6, 400, 90, 30, 0, false } });      // Acid Rumble
        ex[2].drive = 45; ex[2].rel = 140; ex[2].tilt = 2;
        ex[3]  = D({ { kPuls,    0,  380,  45, 25, 0, false }, { kVerb, -5, 240, 30, 40, 0, false } });      // Tribal Roll
        ex[3].duckSrc = 5; ex[3].swing = 30; ex[3].rel = 150; ex[3].curve = 3;
        ex[4]  = D({ { kVerb,    0,  260,  40, 45, 0, false } });                                             // Shuffle
        ex[4].duckSrc = 4; ex[4].swing = 55; ex[4].depth = 90; ex[4].rel = 90; ex[4].curve = 1;
        ex[5]  = D({ { kFund,    0,  180,  40, 20, 0, true }, { kVerb, -8, 220, 30, 35, 0, false } });       // Sub Pulse
        ex[5].pump = 70; ex[5].swell = 10;
        ex[6]  = D({ { kKessel,  0,  260,  20, 55, 0, false }, { kFund, -6, 160, 15, 45, 0, false } });     // Octave Stack
        ex[7]  = D({ { kDrone,   0,  500,  90, 75, 0, false }, { kGrain, -8, 600, 30, 70, 0, false } });    // Bell Drone
        ex[7].width = 130;
        ex[8]  = D({ { kBeat,    0,  280,  92, 80, 0, false }, { kVerb, -7, 200, 25, 50, 0, false } });      // Reese Roller
        ex[8].glue = 20;
        ex[9]  = D({ { kKessel,  0,  320,  55, 90, 0, false }, { kPuls, -6, 300, 40, 40, 25, false } });    // Hypno Kessel
        ex[9].rel = 240;
        ex[10] = D({ { kGrain,   0,  500,  70, 30, 0, false }, { kSog, -4, 280, 50, 60, 0, false } });       // Dust Cloud
        ex[10].width = 140;
        ex[11] = D({ { kDrift,   0,  420,  50, 90, 0, false }, { kVerb, -6, 220, 30, 45, 0, false } });      // Barber Pole
        ex[11].width = 130;
        ex[12] = D({ { kWalze,   0,  900,  95, 50, 0, false } });                                             // Shredder
        ex[12].drive = 80; ex[12].tilt = 3; ex[12].glue = 35;
        ex[13] = D({ { kVerb,    0,  120,  20, 80, 0, false }, { kDrift, -6, 200, 20, 60, 0, false } });     // Underwater
        ex[13].width = 140; ex[13].tilt = -3;
        ex[14] = D({ { kSog,     0,  320,  70, 100, 0, false }, { kVerb, -9, 200, 20, 40, 0, false } });     // Reverse Wash
        ex[14].depth = 100; ex[14].rel = 40;
        ex[15] = D({ { kVerb,   -2,  300,  50, 50, 0, false }, { kFund, -8, 180, 30, 30, 0, false },
                     { kPuls,   -6,  400,  55, 40, 0, true }, { kWalze, -9, 600, 60, 40, 0, false } });      // Peak Time
        ex[15].pump = 35; ex[15].glue = 40; ex[15].drive = 40;
        // v1.2: the pattern and tape engines. Time picks the pattern: (index + 0.5) / 8 * 100.
        //                    module    level  tone  char  time  off  grv
        ex[16] = D({ { kGate,     0,  260,  60,  6, 0, false }, { kFund, -9, 170, 20, 30, 0, false } });     // Gated Room
        ex[17] = D({ { kGate,     0,  300,  35, 31, 0, false }, { kReverse, -4, 260, 40, 60, 0, false } });  // Chopped Wash
        ex[17].depth = 95; ex[17].rel = 80;
        ex[18] = D({ { kRoll,     0,  220,  35,  6, 0, false }, { kVerb, -9, 200, 25, 40, 0, false } });     // Rolling Low
        ex[18].mono = 150;
        ex[19] = D({ { kRoll,     0,  260,  45, 44, 0, false }, { kVerb, -8, 220, 30, 40, 0, false } });     // Octave Roller
        ex[20] = D({ { kRoll,     0,  700,  85, 81, 0, false }, { kTape, -8, 400, 50, 58, 0, false } });     // Acid Line
        ex[20].drive = 40; ex[20].tilt = 2;
        ex[21] = D({ { kReverse,  0,  300,  55, 90, 0, false }, { kFund, -9, 170, 20, 30, 0, false } });     // Backwards
        ex[21].depth = 100; ex[21].rel = 40;
        ex[22] = D({ { kTape,     0,  280,  35, 58, 0, false }, { kVerb, -7, 200, 25, 55, 0, false } });     // Dub Tape
        ex[22].rel = 300; ex[22].width = 120;
        ex[23] = D({ { kTape,     0,  350,  90, 42, 0, true }, { kGate, -6, 300, 45, 94, 0, false } });      // Worn Tape
        ex[23].pump = 40; ex[23].drive = 30;
        // v1.3
        //                    module    level  tone  char  time  off  grv
        ex[24] = D({ { kVerb,     0,  150,  15, 90, 0, false }, { kSog, -6, 200, 40, 70, 0, false } });       // Fog Bank
        ex[24].rel = 360; ex[24].drive = 5;
        ex[25] = D({ { kTape,     0,  220,  25, 92, 0, false }, { kVerb, -8, 160, 20, 70, 0, false } });      // Tape Space
        ex[25].rel = 340; ex[25].width = 120;
        ex[26] = D({ { kDrift,    0,  350,  30, 70, 0, false }, { kPuls, -6, 300, 35, 58, 0, false } });      // Spiral
        ex[26].width = 130;
        ex[27] = D({ { kKessel,   0,  300,  40, 70, 0, false }, { kGate, -4, 280, 50, 69, 0, false } });      // Loop Machine
        ex[28] = D({ { kPuls,     0,  360,  50, 58, 0, false }, { kGate, -5, 300, 40, 56, 0, false } });      // Pulse Field
        ex[29] = D({ { kVerb,     0,  320,  70, 55, 0, false }, { kFund, -6, 180, 30, 35, 0, false } });      // Steamroller
        ex[29].drive = 55; ex[29].glue = 35;
        ex[30] = D({ { kVerb,     0,  260,  40, 50, 0, false }, { kPull, -5, 160, 40, 50, 0, true } });       // Floor Filler
        ex[30].pump = 45; ex[30].swell = 40;
        ex[31] = D({ { kWalze,    0,  400,  40, 50, 0, false }, { kVerb, -4, 260, 40, 45, 0, false },
                     { kFund,    -8,  170,  20, 30, 0, false } });                                             // Engine Room
        ex[32] = D({ { kWalze,    0,  700,  85, 50, 0, false }, { kTape, -6, 500, 80, 42, 0, false } });      // Grinder
        ex[32].drive = 60;
        ex[33] = D({ { kTape,     0,  500,  95, 42, 0, false }, { kDrift, -6, 400, 60, 40, 0, false } });     // Rust
        ex[33].drive = 40;
        ex[34] = D({ { kVerb,     0,  600,  95, 40, 0, false }, { kKessel, -6, 350, 70, 60, 0, false } });    // Concrete
        ex[34].drive = 70; ex[34].glue = 30;
        ex[35] = D({ { kGate,     0,  280,  55, 81, 0, false }, { kFund, -9, 170, 20, 30, 0, false } });      // Triplet Pump
        ex[35].duckSrc = 5; ex[35].rel = 140;
        ex[36] = D({ { kRoll,     0,  240,  30, 94, 0, false }, { kGate, -4, 260, 45, 6, 0, false } });       // Skipping Stone
        ex[37] = D({ { kRoll,     0,  260,  40, 56, 0, false }, { kVerb, -9, 200, 25, 40, 0, false } });      // Fifth Roller
        ex[38] = D({ { kRoll,     0,  300,  50, 69, 0, false }, { kReverse, -6, 260, 40, 60, 0, false } });   // Minor Groove
        ex[39] = D({ { kGrain,    0,  900,  90, 20, 0, false }, { kDrift, -6, 500, 70, 40, 0, false } });     // Glass Cloud
        ex[39].width = 150;
        // Levels: the rumble/kick balance of v1.0 (Rumble 0 dB). Only sounds outside the v1.0 range
        // (solo RMS -8.5 .. -15.6 dB with the test kick) are brought back to its edge.
        ex[7].rumble = -2.5f; ex[13].rumble = -1.0f; ex[5].rumble = 3.5f; ex[14].rumble = 4.0f;

        auto values = [&](const Def& d, int slot) {
            std::vector<float> v((size_t)numParams());
            for (int i = 0; i < numParams(); ++i) v[(size_t)i] = param(i).def;
            v[kRumble] = d.rumble; v[kPreset] = (float)slot; v[kPitch] = d.pitch;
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
            return v;
        };
        for (int p = 0; p < kPresets; ++p)
        {
            const std::vector<float> v = values(defs[p], p);
            for (int i = 0; i < kNumParams; ++i) factory_[p][i] = table_[p][i] = v[(size_t)i];
        }
        for (int p = 0; p < kExtras; ++p)
        {
            const std::vector<float> e = values(ex[p], p % kPresets);
            for (int i = 0; i < kNumParams; ++i) extra_[p][i] = e[(size_t)i];
        }
        // v1.4: the factory sounds are built-in programs again (the MPC's preset menu in the plugin's top bar),
        // grouped by category, "Category: Name". No .xpl files: the SDK asks for one or the other, never both.
        for (int k = 0; k < kSounds; ++k)
        {
            std::vector<float> v(soundValues(k), soundValues(k) + kNumParams);
            for (int i = 0; i < kNumParams; ++i) if (isPerformanceParam(i)) v[(size_t)i] = param(i).def;
            v[kSound] = (float)k;
            addProgram(soundLabel(k).c_str(), std::move(v));
        }
        // the parameters start as slot 1
        for (int i = 0; i < kNumParams; ++i) if (isPresetParam(i)) set(i, table_[0][i]);
    }

    void handleRequests(const mpc::ProcessContext& ctx)
    {
        // 1. the Preset parameter moved (screen, Q-Link, automation)
        const int p = getInt(kPreset);
        if (p != lastPresetParam_) { lastPresetParam_ = p; pendingPreset_ = p; blocksWaiting_ = 0; }

        // 1b. the Sound browser moved: any factory sound, into the current sound (the slot stays)
        const int snd = getInt(kSound);
        if (snd != lastSound_) { lastSound_ = snd; pendingSound_ = snd; soundWaiting_ = 0; }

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

    void applySound(int k)
    {
        if (k < 0 || k >= kSounds) return;
        const float* v = soundValues(k);
        for (int i = 0; i < kNumParams; ++i) if (isPresetParam(i)) set(i, v[i]);
    }

    // ----- the factory sound list: the 16 slot sounds and the 40 others, grouped by category ----------------
    static constexpr int kSounds = kPresets + kExtras;
    static int categoryRank(const char* c)
    {
        static const char* order[] = { "Driving", "Deep", "Hypnotic", "Industrial", "Groove", "Bassline", "Texture" };
        for (int i = 0; i < 7; ++i) if (std::strcmp(order[i], c) == 0) return i;
        return 7;
    }
    void buildSoundList()
    {
        int n = 0;
        for (int r = 0; r <= 7; ++r)
        {
            for (int p = 0; p < kPresets; ++p) if (categoryRank(kPresetFolders[p]) == r) soundRef_[n++] = p;
            for (int e = 0; e < kExtras; ++e) if (categoryRank(kExtraFolders[e]) == r) soundRef_[n++] = kPresets + e;
        }
    }
    // "Category: Name", within the 24 characters a VST2 program name may have
    std::string soundLabel(int k) const
    {
        const int ref = soundRef_[k];
        const char* cat = ref < kPresets ? kPresetFolders[ref] : kExtraFolders[ref - kPresets];
        const char* name = ref < kPresets ? kPresetNames[ref] : kExtraNames[ref - kPresets];
        std::string s = std::string(cat) + ": " + name;
        if (s.size() > 24) s = std::string(cat).substr(0, 3) + ": " + name;
        return s;
    }
    const float* soundValues(int k) const
    {
        const int ref = soundRef_[k];
        return ref < kPresets ? factory_[ref] : extra_[ref - kPresets];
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

    // The factory sound goes back into the bank and is heard at once.
    void restoreFactory(int p)
    {
        if (p < 0 || p >= kPresets) return;
        std::memcpy(table_[p], factory_[p], sizeof(table_[p]));
        applyPreset(p);
    }

    // ----- master helpers ------------------------------------------------------------------------
    void updateMasterFilters()
    {
        const float mono = get(kMonoFreq), sub = get(kSubCut), tilt = get(kTilt);
        if (mono != lastMono_ && mono >= 20.0f)
        {
            const BiquadCoeffs hp = BiquadCoeffs::highpass(sr_, mono, 0.7071f);
            for (auto& b : xHp_) b.setCoeffs(hp);
            xAp_.setCoeffs(BiquadCoeffs::allpass(sr_, mono, 0.7071f));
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
    Biquad subCut_[2], xHp_[2], xAp_, tiltLo_, tiltHi_, tiltLoR_, tiltHiR_;
    Smoother rumbleGain_, kickGain_, outGain_;
    float duckSmooth_ = 0, duckGain_ = 1, duckEnv_ = 1, duckT_ = 1e9f;
    float limRelease_ = 0, limGain_ = 1;
    float glueAtk_ = 0, glueRel_ = 0, glueEnv_ = 0, glueGain_ = 1;
    float lastMono_ = -1, lastSubCut_ = -1, lastTilt_ = 999;
    double prevGridPos_ = -1.0;
    double freeClock_ = 0.0;   // beats, when the transport is stopped: snapped to the beat on every kick
    float tunedHz_ = 55.0f;
    // dB -> gain, recomputed only when the dB value changes (-35.9 dB and below = silence)
    float dbIn_[10] = { 1e9f, 1e9f, 1e9f, 1e9f, 1e9f, 1e9f, 1e9f, 1e9f, 1e9f, 1e9f }, dbOut_[10] = {};
    float cachedDb(int slot, float db)
    {
        if (db != dbIn_[slot]) { dbIn_[slot] = db; dbOut_[slot] = db <= -35.9f ? 0.0f : dbToGain(db); }
        return dbOut_[slot];
    }
    int lastPitch_ = 9999, lastNote_ = -1; float pitchRatio_ = 1.0f, manualHz_ = 55.0f;
    bool hitLastBlock_ = false;

    float table_[kPresets][kNumParams] = {};
    float factory_[kPresets][kNumParams] = {};
    float extra_[kExtras][kNumParams] = {};   // the 16 browser-only factory sounds (presets.json is made from these)
    float staged_[kPresets][kNumParams] = {};
    std::atomic<bool> stagedValid_{false};

    int lastPresetParam_ = 0, pendingPreset_ = -1, blocksWaiting_ = 0;
    int soundRef_[kPresets + kExtras] = {};
    int lastSound_ = 0, pendingSound_ = -1, soundWaiting_ = 0;
    float perf_[kNumParams] = {};
    bool perfValid_ = false;
    int lastProgram_ = 0;
    std::atomic<bool> stateLoaded_{false};
    mpcrumble::Bus* bus_ = nullptr;
    int lastLink_ = 0;
    uint32_t busSeq_ = 0;
};

MPC_PLUGIN_ENTRY(MPCrumble)
