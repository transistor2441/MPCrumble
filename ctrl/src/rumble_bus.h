// rumble_bus.h - the link between MPCrumble Ctrl (instrument, receives MIDI) and MPCrumble (effect, no MIDI).
//
// SPDX-License-Identifier: MIT
//
// Why this exists
// ---------------
// On the MPC an insert effect receives no MIDI at all (docs/host-contract.md). To change MPCrumble's preset
// from notes, CCs or program changes, a tiny silent instrument (MPCrumble Ctrl) sits on a MIDI track, reads
// the MIDI, and posts the wanted preset number here. Every MPCrumble instance reads it once per block.
//
// How the two libraries find the same memory
// ------------------------------------------
// Both plugins are loaded into the same MPC process, but as separate shared libraries, so they do not share
// globals. The first one to start allocates one small Bus (never freed, ~100 bytes) and writes its address
// into a process environment variable; the other reads it back. This touches nothing outside the MPC process:
// no file, no /dev/shm, no system setting. It is done in the constructors (UI thread), never in process().
//
// Four links (A..D) let one Ctrl drive several MPCrumble instances separately, or all of them.
// This file is duplicated byte for byte in both projects: change both together, and bump kBusVersion when
// the layout changes (an old and a new build then simply do not see each other, instead of misreading).

#ifndef MPCRUMBLE_BUS_H
#define MPCRUMBLE_BUS_H

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

namespace mpcrumble {

constexpr uint32_t kBusMagic = 0x524D4231u;   // "RMB1"
constexpr uint32_t kBusVersion = 1;
constexpr int kNumLinks = 4;                  // A, B, C, D

struct LinkSlot
{
    std::atomic<uint32_t> seq{0};     // incremented after every post
    std::atomic<int32_t> preset{-1};  // 0-based preset number of the last post
};

struct Bus
{
    uint32_t magic = kBusMagic;
    uint32_t version = kBusVersion;
    LinkSlot links[kNumLinks];
};

// Returns the process-wide bus, creating it on first use. Call from a constructor, not from process().
inline Bus* acquireBus()
{
    static const char* kVar = "MPCRUMBLE_BUS_V1";
    if (const char* s = std::getenv(kVar))
    {
        const unsigned long long p = std::strtoull(s, nullptr, 16);
        Bus* b = reinterpret_cast<Bus*>((uintptr_t)p);
        if (b != nullptr && b->magic == kBusMagic && b->version == kBusVersion) return b;
    }
    Bus* b = new Bus();   // intentionally never deleted: other libraries may hold it
    char buf[40];
    std::snprintf(buf, sizeof(buf), "%llx", (unsigned long long)(uintptr_t)b);
#if defined(_WIN32)
    _putenv_s(kVar, buf);
#else
    setenv(kVar, buf, 1);
#endif
    return b;
}

// Ctrl side: post a preset to one link (0..3).
inline void postPreset(Bus* bus, int link, int preset)
{
    if (bus == nullptr || link < 0 || link >= kNumLinks) return;
    bus->links[link].preset.store(preset, std::memory_order_relaxed);
    bus->links[link].seq.fetch_add(1, std::memory_order_release);
}

// Effect side: has a new preset been posted on this link since lastSeq? Updates lastSeq.
inline bool pollPreset(Bus* bus, int link, uint32_t& lastSeq, int& presetOut)
{
    if (bus == nullptr || link < 0 || link >= kNumLinks) return false;
    const uint32_t s = bus->links[link].seq.load(std::memory_order_acquire);
    if (s == lastSeq) return false;
    lastSeq = s;
    presetOut = bus->links[link].preset.load(std::memory_order_relaxed);
    return true;
}

inline uint32_t currentSeq(Bus* bus, int link)
{
    if (bus == nullptr || link < 0 || link >= kNumLinks) return 0;
    return bus->links[link].seq.load(std::memory_order_acquire);
}

} // namespace mpcrumble

#endif
