// MPCrumble Ctrl - the MIDI remote for MPCrumble. A silent instrument: put it on a MIDI track (or any track that
// receives the notes / CCs / program changes you want to use) and it recalls MPCrumble presets live.
//
// SPDX-License-Identifier: MIT
//
// Why a second plugin: on the MPC an insert effect receives no MIDI at all, so MPCrumble cannot hear notes or
// program changes itself. This instrument hears them and posts the preset number on a link (A..D) that the
// MPCrumble instances read once per block (rumble_bus.h). It makes no sound.
//
// What it listens to (each can be switched off):
//   Notes        Base Note .. Base Note + 15 -> presets 1..16 (the 16 pads of a bank from C1 = 36 by default),
//                Base Note + 16 -> previous preset, Base Note + 17 -> next preset.
//   Prog Change  program n -> preset (n mod 16) + 1. Bank Select is ignored.
//   CC           one controller number. Mode Value: value 0..15 = preset 1..16 (higher values ignored).
//                Mode Zones: the 0..127 range is cut into 16 zones, handy for a knob or fader.
//   Channel      Omni, or one MIDI channel.
//   Link         which MPCrumble instances follow: All, or only those whose Link is A, B, C or D.

#include "mpc_plugin.h"
#include "rumble_bus.h"

#include <cstdio>

namespace {

constexpr int kPresets = 16;

enum ParamIndex
{
    kChannel = 0,   // Omni, 1..16 (parameter 0: the MPC nudges it on load; it only filters MIDI, no side effect)
    kLink,          // All, A, B, C, D
    kNotes,         // On/Off
    kBaseNote,      // MIDI note of preset 1
    kProgChange,    // On/Off
    kCC,            // On/Off
    kCCNumber,      // controller number
    kCCMode,        // Value, Zones
    kLast,          // display only: the last preset sent
    kNumParams
};

const char* kNoteNames[12] = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };

} // namespace

class MPCrumbleCtrl : public mpc::Plugin
{
public:
    static mpc::PluginInfo makeInfo()
    {
        mpc::PluginInfo info;
        info.name         = "MPCrumble Ctrl";
        info.vendor       = "transistor2441";
        info.uniqueId     = MPC_FOURCC('C', 'r', 'Q', '0');   // must match plugin.json "uid"
        info.version      = 1000;
        info.isInstrument = true;
        info.numInputs    = 0;
        info.numOutputs   = 2;   // silent
        info.tailSamples  = 1;
        return info;
    }

    MPCrumbleCtrl() : mpc::Plugin(makeInfo())
    {
        using namespace mpc;
        std::vector<std::string> channels = { "Omni" };
        for (int c = 1; c <= 16; ++c) channels.push_back(std::to_string(c));
        std::vector<std::string> last = { "-" };
        for (int p = 1; p <= kPresets; ++p) last.push_back(std::to_string(p));

        addParam(choiceParam("channel", "Channel",   channels, 0));
        addParam(choiceParam("link",    "Link",      {"All", "A", "B", "C", "D"}, 1));
        addParam(boolParam  ("notes",   "Notes",     true));
        addParam(intParam   ("base",    "Base Note", 0, 110, 36));
        addParam(boolParam  ("pc",      "Prog Chg",  true));
        addParam(boolParam  ("cc",      "CC",        true));
        addParam(intParam   ("ccnum",   "CC Number", 0, 127, 102));
        addParam(choiceParam("ccmode",  "CC Mode",   {"Value", "Zones"}, 1));
        Param lp = choiceParam("last",  "Last",      last, 0);
        lp.automatable = false;
        addParam(lp);
        if (numParams() != kNumParams) mpc::log("MPCrumble Ctrl: parameter count mismatch");
        bus_ = mpcrumble::acquireBus();
    }

    void reset() override { current_ = getInt(kLast) - 1; }

    void process(mpc::ProcessContext& ctx) override
    {
        // Outputs are already silent (0 inputs: the framework clears them). Only MIDI matters here.
        const int chan = getInt(kChannel);          // 0 = Omni
        const int base = getInt(kBaseNote);
        const bool notes = getBool(kNotes), pc = getBool(kProgChange), cc = getBool(kCC);
        const int ccNum = getInt(kCCNumber);
        const bool zones = getInt(kCCMode) == 1;

        for (int e = 0; e < ctx.numMidiEvents; ++e)
        {
            const mpc::MidiEvent& ev = ctx.midi[e];
            if (chan != 0 && ev.channel() + 1 != chan) continue;
            int preset = -1;
            if (notes && ev.isNoteOn())
            {
                const int n = ev.note() - base;
                if (n >= 0 && n < kPresets) preset = n;
                else if (n == kPresets) preset = current_ <= 0 ? kPresets - 1 : current_ - 1;       // previous
                else if (n == kPresets + 1) preset = current_ < 0 ? 0 : (current_ + 1) % kPresets;  // next
            }
            else if (pc && ev.isProgramChange())
                preset = ev.data[1] % kPresets;
            else if (cc && ev.isController() && ev.controller() == ccNum)
            {
                const int v = ev.controllerValue();
                preset = zones ? v * kPresets / 128 : (v < kPresets ? v : -1);
            }
            if (preset >= 0) send(preset);
        }
    }

    bool formatValue(int index, float v, std::string& out) override
    {
        if (index == kBaseNote)
        {
            const int n = (int)std::lround(v);
            char buf[16];
            std::snprintf(buf, sizeof buf, "%s%d", kNoteNames[n % 12], n / 12 - 2);   // MPC naming: 36 = C1
            out = buf; return true;
        }
        return false;
    }

private:
    void send(int preset)
    {
        const int link = getInt(kLink);   // 0 = All
        if (link == 0) for (int l = 0; l < mpcrumble::kNumLinks; ++l) mpcrumble::postPreset(bus_, l, preset);
        else mpcrumble::postPreset(bus_, link - 1, preset);
        current_ = preset;
        set(kLast, (float)(preset + 1));
    }

    mpcrumble::Bus* bus_ = nullptr;
    int current_ = -1;
};

MPC_PLUGIN_ENTRY(MPCrumbleCtrl)
