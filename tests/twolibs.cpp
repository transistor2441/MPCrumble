// Loads MPCrumble Ctrl and MPCrumble as two separate shared libraries (like the MPC does) and checks that
// MIDI sent to Ctrl changes the effect's preset through the in-process bus.
#include <dlfcn.h>
#include <cstdio>
#include <cstring>
#include <vector>
#include <cmath>
#include "mpc_vst2_abi.h"

static VstTimeInfo ti;
static VstIntPtr host(AEffect*, VstInt32 op, VstInt32, VstIntPtr, void*, float)
{
    if (op == audioMasterVersion) return 2400;
    if (op == audioMasterGetTime) { ti.sampleRate = 44100; ti.tempo = 128; ti.flags = kVstTempoValid | kVstPpqPosValid | kVstTransportPlaying; return (VstIntPtr)&ti; }
    return 0;
}
static AEffect* load(const char* path)
{
    void* h = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!h) { std::printf("dlopen %s: %s\n", path, dlerror()); return nullptr; }
    auto entry = (AEffect* (*)(audioMasterCallback))dlsym(h, "VSTPluginMain");
    AEffect* e = entry(host);
    e->dispatcher(e, effSetSampleRate, 0, 0, nullptr, 44100.0f);
    e->dispatcher(e, effSetBlockSize, 0, 128, nullptr, 0);
    e->dispatcher(e, effOpen, 0, 0, nullptr, 0);
    e->dispatcher(e, effMainsChanged, 0, 1, nullptr, 0);
    return e;
}
static void run(AEffect* e, int blocks)
{
    std::vector<float> l(128, 0.0f), r(128, 0.0f);
    float* io[2] = { l.data(), r.data() };
    for (int b = 0; b < blocks; ++b) e->processReplacing(e, io, io, 128);
}
static void midi(AEffect* e, unsigned char s, unsigned char d1, unsigned char d2)
{
    VstMidiEvent me; std::memset(&me, 0, sizeof me);
    me.type = kVstMidiType; me.byteSize = sizeof me; me.midiData[0] = (char)s; me.midiData[1] = (char)d1; me.midiData[2] = (char)d2;
    struct { VstInt32 n; VstIntPtr reserved; VstEvent* ev[2]; } evs = { 1, 0, { (VstEvent*)&me, nullptr } };
    e->dispatcher(e, effProcessEvents, 0, 0, &evs, 0);
}
static void show(AEffect* e, int idx, const char* label)
{
    char buf[64] = {}; e->dispatcher(e, effGetParamDisplay, idx, 0, buf, 0);
    std::printf("  %-28s %s\n", label, buf);
}
int main()
{
    AEffect* ctrl = load("build/test/mpcrumble-ctrl.so");
    AEffect* fxA  = load("build/test/mpcrumble.so");
    if (!ctrl || !fxA) return 1;
    // second effect instance on link B
    AEffect* fxB = ((AEffect* (*)(audioMasterCallback))dlsym(dlopen("build/test/mpcrumble.so", RTLD_NOW | RTLD_LOCAL), "VSTPluginMain"))(host);
    fxB->dispatcher(fxB, effSetSampleRate, 0, 0, nullptr, 44100.0f); fxB->dispatcher(fxB, effSetBlockSize, 0, 128, nullptr, 0);
    fxB->dispatcher(fxB, effOpen, 0, 0, nullptr, 0);
    fxB->setParameter(fxB, 6 /* Link */, 2.0f / 4.0f);   // B
    fxB->dispatcher(fxB, effMainsChanged, 0, 1, nullptr, 0);
    fxA->setParameter(fxA, 5 /* Change At */, 0.0f);     // Now
    fxB->setParameter(fxB, 5, 0.0f);
    run(fxA, 4); run(fxB, 4);
    std::printf("start:\n"); show(fxA, 4, "effect A preset"); show(fxB, 4, "effect B preset"); show(fxB, 6, "effect B link");

    std::printf("Ctrl (link A) gets Program Change 6 on channel 1:\n");
    midi(ctrl, 0xC0, 6, 0); run(ctrl, 1); run(fxA, 2); run(fxB, 2);
    show(fxA, 4, "effect A preset"); show(fxA, 28, "effect A slot 1 module"); show(fxB, 4, "effect B preset"); show(ctrl, 8, "ctrl Last");

    std::printf("Ctrl link -> All, note C1+9 (45):\n");
    ctrl->setParameter(ctrl, 1, 0.0f);
    midi(ctrl, 0x90, 45, 100); run(ctrl, 1); run(fxA, 2); run(fxB, 2);
    show(fxA, 4, "effect A preset"); show(fxB, 4, "effect B preset");

    std::printf("next-preset note (36+17):\n");
    midi(ctrl, 0x90, 53, 100); run(ctrl, 1); run(fxA, 2);
    show(fxA, 4, "effect A preset");

    std::printf("CC 102 = 127 in Zones mode:\n");
    midi(ctrl, 0xB0, 102, 127); run(ctrl, 1); run(fxA, 2);
    show(fxA, 4, "effect A preset");

    std::printf("channel filter 2, PC on channel 1 is ignored:\n");
    ctrl->setParameter(ctrl, 0, 2.0f / 16.0f);
    midi(ctrl, 0xC0, 1, 0); run(ctrl, 1); run(fxA, 2);
    show(fxA, 4, "effect A preset"); show(ctrl, 0, "ctrl channel");
    return 0;
}
