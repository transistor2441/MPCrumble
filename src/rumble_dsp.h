// rumble_dsp.h - building blocks of MPCrumble: kick detector with pitch tracking, a dark FDN reverb,
// a Hilbert frequency shifter, and the eleven rumble modules a slot can run.
//
// SPDX-License-Identifier: MIT
//
// Every buffer is allocated in prepare(); process paths only do arithmetic and table lookups.
// All modules are mono in (the kick), stereo out, and are written from scratch for this plugin.

#ifndef MPCRUMBLE_DSP_H
#define MPCRUMBLE_DSP_H

#include "dsp/math.h"
#include "dsp/onepole.h"
#include "dsp/smoother.h"
#include "dsp/biquad.h"
#include "dsp/svf.h"
#include "dsp/delay_line.h"
#include "dsp/oscillator.h"
#include "dsp/noise.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace rumble {

using namespace mpc::dsp;

// ------------------------------------------------------------------------------------------------
// Kick detector: low-band envelope, adaptive threshold, rising-edge test, 80 ms lockout.
// Pitch: period of the low-passed kick between 60 and 200 ms after the hit (zero crossings, later ones weigh more).
// ------------------------------------------------------------------------------------------------
class KickDetector
{
public:
    void prepare(double sr)
    {
        sr_ = (float)sr;
        lp1_.setCutoff(180.0f, sr); lp2_.setCutoff(180.0f, sr);
        pitchLp_.setCoeffs(BiquadCoeffs::lowpass(sr, 140.0f, 0.7071f));
        atk_ = onePoleCoeff(0.5f, sr); rel_ = onePoleCoeff(25.0f, sr);
        slow_ = onePoleCoeff(40.0f, sr);
        peakDecay_ = std::exp(-1.0f / (2.5f * sr_));
        lockSamples_ = (int)(0.080f * sr_);
        winStart_ = (int)(0.060f * sr_); winEnd_ = (int)(0.200f * sr_);
        reset();
    }
    void reset()
    {
        lp1_.reset(); lp2_.reset(); pitchLp_.reset();
        env_ = envSlow_ = peak_ = hitMax_ = 0.0f; armed_ = true; lockout_ = 0;
        since_ = 1 << 30; prev_ = 0.0f; lastCross_ = -1.0f; perSum_ = 0.0f; perCount_ = 0;
    }
    // sens 0..1: higher = reacts to quieter kicks relative to the recent loudest.
    void setSensitivity(float sens01) { frac_ = 0.75f - 0.6f * clamp(sens01, 0.0f, 1.0f); }

    // Returns true on the sample a kick is detected.
    bool process(float x)
    {
        const float low = lp2_.process(lp1_.process(x));
        const float a = std::fabs(low);
        env_ += (a > env_ ? atk_ : rel_) * (a - env_);
        envSlow_ += slow_ * (env_ - envSlow_);
        { const float pd = peak_ * peakDecay_; peak_ = pd > env_ ? pd : env_; }
        if (lockout_ > 0) --lockout_;
        const float thr = peak_ * frac_ > kFloor ? peak_ * frac_ : kFloor;
        bool hit = false;
        if (armed_ && lockout_ == 0 && env_ > thr && env_ > 1.35f * envSlow_ + 1.0e-5f)
        {
            hit = true; armed_ = false; lockout_ = lockSamples_; hitMax_ = env_;
            since_ = 0; lastCross_ = -1.0f; perSum_ = 0.0f; perCount_ = 0;
        }
        if (!armed_)
        {
            if (env_ > hitMax_) hitMax_ = env_;
            if (lockout_ == 0 && (env_ < 0.55f * hitMax_ || env_ < 0.5f * thr)) armed_ = true;
        }
        // pitch: positive-going zero crossings of the low-passed signal inside the window
        const float p = pitchLp_.process(x);
        if (since_ < winEnd_)
        {
            if (since_ > winStart_ && prev_ <= 0.0f && p > 0.0f)
            {
                const float t = (float)since_ - 1.0f + prev_ / (prev_ - p);   // sub-sample crossing
                if (lastCross_ >= 0.0f)
                {
                    const float per = t - lastCross_;
                    // later periods weigh more: the pitch sweep of the kick has settled by then
                    if (per > sr_ / 160.0f && per < sr_ / 28.0f)
                    { perSum_ = perCount_ == 0 ? per : 0.4f * perSum_ + 0.6f * per; ++perCount_; }
                }
                lastCross_ = t;
            }
            if (++since_ == winEnd_ && perCount_ >= 1)
                hz_ = clamp(sr_ / perSum_, 30.0f, 150.0f);
        }
        prev_ = p;
        return hit;
    }
    float kickHz() const { return hz_; }
    float envelope() const { return env_; }
    float peak() const { return peak_; }

private:
    static constexpr float kFloor = 0.003f;   // about -50 dBFS on the low band
    float sr_ = 44100.0f;
    OnePoleLP lp1_, lp2_;
    Biquad pitchLp_;
    float atk_ = 0, rel_ = 0, slow_ = 0, peakDecay_ = 0, frac_ = 0.4f;
    float env_ = 0, envSlow_ = 0, peak_ = 0, hitMax_ = 0;
    bool armed_ = true; int lockout_ = 0, lockSamples_ = 0;
    int since_ = 1 << 30, winStart_ = 0, winEnd_ = 0;
    float prev_ = 0, lastCross_ = -1, perSum_ = 0; int perCount_ = 0;
    float hz_ = 55.0f;
};

// ------------------------------------------------------------------------------------------------
// Dark 8-line feedback delay network (Hadamard mixing), mono in, stereo out.
// ------------------------------------------------------------------------------------------------
class Fdn
{
public:
    static constexpr int N = 8;
    // v1.5: the network runs at half the sample rate. Everything it feeds is low-passed below 2 kHz (slot Tone)
    // and the loop is damped at 1.4-4 kHz, so nothing audible is lost, and it costs half as much.
    // In: the mean of two samples. Out: linear interpolation between two network steps (one step of latency).
    void prepare(double sr)
    {
        sr_ = (float)sr * 0.5f;
        size_ = 1; while (size_ < (int)(0.16f * sr_)) size_ <<= 1;   // 160 ms per line max
        mask_ = size_ - 1;
        for (int k = 0; k < N; ++k) { buf_[k].assign((size_t)size_, 0.0f); damp_[k].setCutoff(2200.0f, sr_); }
        inHp_.setCutoff(28.0f, sr_);
        lastScale_ = lastT60_ = lastDamp_ = -1.0f;
        set(1.0f, 1.5f, 2200.0f);
        reset();
    }
    void reset()
    {
        for (int k = 0; k < N; ++k) { std::fill(buf_[k].begin(), buf_[k].end(), 0.0f); damp_[k].reset(); }
        inHp_.reset(); w_ = 0; phase_ = 0; acc_ = 0.0f;
        prevL_ = prevR_ = curL_ = curR_ = 0.0f;
    }
    // scale 0.5..2 (room size), t60 seconds, damping cutoff Hz. Call per block; it only recomputes on a change.
    void set(float scale, float t60, float dampHz)
    {
        static const float kMs[N] = { 29.3f, 33.7f, 39.1f, 43.9f, 48.7f, 53.3f, 59.9f, 65.1f };
        t60 = t60 > 0.05f ? t60 : 0.05f;
        if (scale != lastScale_ || t60 != lastT60_)
        {
            for (int k = 0; k < N; ++k)
            {
                len_[k] = clamp((int)(kMs[k] * scale * 0.001f * sr_), 8, size_ - 2);
                g_[k] = std::pow(10.0f, -3.0f * (float)len_[k] / (t60 * sr_));
            }
            lastScale_ = scale; lastT60_ = t60;
        }
        if (dampHz != lastDamp_) { for (int k = 0; k < N; ++k) damp_[k].setCutoff(dampHz, sr_); lastDamp_ = dampHz; }
    }
    void process(float x, float& outL, float& outR)
    {
        if (phase_ == 0)
        {
            acc_ = x; phase_ = 1;
            outL = 0.5f * (prevL_ + curL_); outR = 0.5f * (prevR_ + curR_);
            return;
        }
        phase_ = 0;
        step(0.5f * (acc_ + x));
        outL = prevL_; outR = prevR_;
    }

private:
    void step(float x)
    {
        static const float kIn[N] = { 1, -1, 1, -1, 1, 1, -1, -1 };
        float y[N];
        for (int k = 0; k < N; ++k) y[k] = damp_[k].process(buf_[k][(size_t)((w_ - len_[k]) & mask_)]);
        prevL_ = curL_; prevR_ = curR_;
        curL_ = 0.25f * ((y[0] + y[1] + y[2] + y[3]) - (y[4] + y[5] + y[6] + y[7]));
        curR_ = 0.25f * ((y[0] - y[1] + y[2] - y[3]) + (y[4] - y[5] + y[6] - y[7]));
        // 8x8 Hadamard (three butterfly stages, unrolled), normalised by 1/sqrt(8) in the write below
        {
            const float a0 = y[0] + y[1], a1 = y[0] - y[1], a2 = y[2] + y[3], a3 = y[2] - y[3];
            const float a4 = y[4] + y[5], a5 = y[4] - y[5], a6 = y[6] + y[7], a7 = y[6] - y[7];
            const float b0 = a0 + a2, b2 = a0 - a2, b1 = a1 + a3, b3 = a1 - a3;
            const float b4 = a4 + a6, b6 = a4 - a6, b5 = a5 + a7, b7 = a5 - a7;
            y[0] = b0 + b4; y[4] = b0 - b4; y[1] = b1 + b5; y[5] = b1 - b5;
            y[2] = b2 + b6; y[6] = b2 - b6; y[3] = b3 + b7; y[7] = b3 - b7;
        }
        const float in = inHp_.process(x) * 0.5f;
        for (int k = 0; k < N; ++k)
            buf_[k][(size_t)w_] = in * kIn[k] + g_[k] * 0.35355339f * y[k];
        w_ = (w_ + 1) & mask_;
    }

    float sr_ = 22050.0f;
    std::vector<float> buf_[N];
    OnePoleLP damp_[N];
    OnePoleHP inHp_;
    int len_[N] = {}; float g_[N] = {};
    int size_ = 1, mask_ = 0, w_ = 0, phase_ = 0;
    float acc_ = 0, prevL_ = 0, prevR_ = 0, curL_ = 0, curR_ = 0;
    float lastScale_ = -1, lastT60_ = -1, lastDamp_ = -1;
};

// ------------------------------------------------------------------------------------------------
// Hilbert transformer (two chains of four 2nd-order allpasses, Olli Niemitalo's 90 degree design,
// valid roughly 20 Hz .. 20 kHz at 44.1 kHz). Gives an analytic pair (re, im).
// ------------------------------------------------------------------------------------------------
class Hilbert
{
public:
    void reset() { std::memset(this, 0, sizeof(*this)); }
    void process(float x, float& re, float& im)
    {
        static const float a[4] = { 0.6923878f, 0.9360654322959f, 0.9882295226860f, 0.9987488452737f };
        static const float b[4] = { 0.4021921162426f, 0.8561710882420f, 0.9722909545651f, 0.9952884791278f };
        float u = x, v = x;
        for (int i = 0; i < 4; ++i)
        {
            const float ca = a[i] * a[i], cb = b[i] * b[i];
            const float ya = ca * (u + ay2_[i]) - ax2_[i];
            ax2_[i] = ax1_[i]; ax1_[i] = u; ay2_[i] = ay1_[i]; ay1_[i] = ya; u = ya;
            const float yb = cb * (v + by2_[i]) - bx2_[i];
            bx2_[i] = bx1_[i]; bx1_[i] = v; by2_[i] = by1_[i]; by1_[i] = yb; v = yb;
        }
        re = delayed_; delayed_ = u;   // the first chain is delayed by one sample
        im = v;
    }
private:
    float ax1_[4], ax2_[4], ay1_[4], ay2_[4];
    float bx1_[4], bx2_[4], by1_[4], by2_[4];
    float delayed_;
};

// ------------------------------------------------------------------------------------------------
// The modules
// ------------------------------------------------------------------------------------------------
// Order is permanent (projects store the number): new modules go at the end.
enum Module { kOff = 0, kVerb, kSog, kPuls, kFund, kPull, kBeat, kDrone, kKessel, kWalze, kDrift, kGrain,
              kGate, kRoll, kReverse, kTape, kNumModules };

inline const char* const* moduleNames()
{
    static const char* n[kNumModules] = { "Off", "VERB", "SOG", "PULS", "FUND", "PULL", "BEAT", "DRONE",
                                          "KESSEL", "WALZE", "DRIFT", "GRAIN", "GATE", "ROLL", "REVERSE", "TAPE" };
    return n;
}

// Echo divisions used by PULS (beats)
inline float pulsDivision(float time01, const char** name = nullptr)
{
    static const float beats[6] = { 0.25f, 1.0f / 3.0f, 0.5f, 0.75f, 1.0f, 1.5f };
    static const char* names[6] = { "1/16", "1/8T", "1/8", "3/16", "1/4", "3/8" };
    const int i = clamp((int)(time01 * 5.999f), 0, 5);
    if (name) *name = names[i];
    return beats[i];
}
// Swell lengths used by PULL (beats)
inline float pullLength(float time01, const char** name = nullptr)
{
    static const float beats[6] = { 0.25f, 0.5f, 1.0f, 2.0f, 4.0f, 8.0f };
    static const char* names[6] = { "1/16", "1/8", "1/4", "1/2", "1 bar", "2 bars" };
    const int i = clamp((int)(time01 * 5.999f), 0, 5);
    if (name) *name = names[i];
    return beats[i];
}
// 16-step patterns (bit n = 16th step n of the bar, step 0 = the downbeat kick) used by GATE.
struct GatePattern { const char* name; uint16_t steps; };
inline const GatePattern& gatePattern(float time01)
{
    static const GatePattern p[8] = {
        { "Offbeat", 0x4444 },   // the "and" of every beat
        { "Gallop",  0xCCCC },   // 3rd and 4th 16th of every beat
        { "Roll",    0xEEEE },   // everything but the kicks
        { "Stutter", 0xAAAA },   // every other 16th, off the kick
        { "Syncope", 0x2448 },   // 3, 6, 10, 13
        { "Dotted",  0x9248 },   // every 3rd 16th: 3, 6, 9, 12, 15
        { "Tresillo",0x4848 },   // 3, 6, 11, 14
        { "Full",    0xFFFF } };
    return p[clamp((int)(time01 * 7.999f), 0, 7)];
}
// 16-step note patterns used by ROLL: -128 = rest, otherwise semitones above the kick's note.
struct RollPattern { const char* name; int8_t notes[16]; };
inline const RollPattern& rollPattern(float time01)
{
    static const int8_t R = -128;
    static const RollPattern p[8] = {
        { "Roll",    { R, 0, 0, 0,  R, 0, 0, 0,  R, 0, 0, 0,  R, 0, 0, 0 } },
        { "Offbeat", { R, R, 0, R,  R, R, 0, R,  R, R, 0, R,  R, R, 0, R } },
        { "Gallop",  { R, R, 0, 0,  R, R, 0, 0,  R, R, 0, 0,  R, R, 0, 0 } },
        { "Octave",  { R, 0, 12, 0, R, 0, 12, 0, R, 0, 12, 0, R, 0, 12, 0 } },
        { "Fifth",   { R, 0, 7, 0,  R, 0, 7, 0,  R, 0, 7, 0,  R, 0, 12, 7 } },
        { "Minor",   { R, 0, 0, 3,  R, 0, 0, 3,  R, 0, 0, 5,  R, 0, 7, 3 } },
        { "Acid",    { R, 0, R, 12, R, R, 0, 3,  R, R, 0, 12, R, R, 7, R } },
        { "Sparse",  { R, R, R, 0,  R, R, R, 0,  R, R, R, 0,  R, R, 0, R } } };
    return p[clamp((int)(time01 * 7.999f), 0, 7)];
}
inline float reverseBeats(float t01) { return 0.25f + 0.75f * t01; }           // 1/16 .. 1 beat

inline float verbT60(float t01) { return 0.25f * std::pow(20.0f, t01); }        // 0.25 .. 5 s
inline float decaySeconds(float t01) { return 0.04f * std::pow(62.5f, t01); }   // 40 ms .. 2.5 s
inline float sogBeats(float t01) { return 0.25f + 1.75f * t01; }                 // 1/16 .. 2 beats
inline float grainMs(float t01) { return 25.0f + 125.0f * t01; }
inline float driftHz(float c01) { return 0.5f + 24.5f * c01 * c01; }

// Modules whose left and right outputs are the same signal.
inline bool isMonoModule(int m)
{
    return m == kOff || m == kFund || m == kPull || m == kDrone || m == kKessel || m == kWalze || m == kRoll;
}

// Per-sample context shared by every slot.
struct SampleCtx
{
    float x = 0;            // mono kick input
    float beatSamples = 22050;
    bool hit = false;       // a kick was detected on this sample
    float tunedHz = 55;     // fundamental for tuned modules (latched at the hit)
    float pos16 = 0;        // position in the bar in 16th steps (0..16): transport, or a clock locked to the kicks
};

// Per-block settings of one slot.
struct SlotSettings
{
    int module = kOff;
    float level = 1.0f;     // linear
    float toneHz = 300;
    float chr = 0.4f;       // 0..1
    float time = 0.5f;      // 0..1
    float offbeat = 0;      // 0..0.5 beat
    bool groove = false;
};

class Slot
{
public:
    void prepare(double sr)
    {
        sr_ = (float)sr;
        fdn_.prepare(sr);
        echo_.prepare((int)(sr_ * 1.6f) + 4);
        for (auto& c : comb_) c.prepare((int)(sr_ / 25.0f) * 2 + 8);
        offL_.prepare((int)(sr_ * 0.8f) + 4); offR_.prepare((int)(sr_ * 0.8f) + 4);
        driftDelay_.prepare((int)(sr_ * 0.8f) + 4);
        for (auto& g : grainBuf_) g.assign((size_t)kGrainCap, 0.0f);
        revCap_ = (int)(sr_ * 1.05f);   // one beat down to 57 BPM
        for (auto& b : revBuf_) b.assign((size_t)revCap_, 0.0f);
        tapeHp_.setCutoff(35.0f, sr); tapeLp_.setCutoff(1200.0f, sr);
        gateSmooth_ = onePoleCoeff(2.5f, sr);
        toneL_.setSampleRate(sr); toneR_.setSampleRate(sr); lastTone_ = -1.0f;
        pulsBp_.setSampleRate(sr);
        walzeLp_.setCutoff(220.0f, sr); walzeSubLp_.setCutoff(90.0f, sr);
        combLp_[0].setCutoff(900.0f, sr); combLp_[1].setCutoff(700.0f, sr); combLp_[2].setCutoff(1100.0f, sr);
        level_.setTime(15.0f, sr); offTime_.setTime(60.0f, sr);
        fadeStep_ = 1.0f / (0.012f * sr_);
        idleLimit_ = (int)(sr_ * 0.9f);   // longer than the offbeat delay and the tone filter's ring
        sineA_.setSampleRate(sr); sineB_.setSampleRate(sr); sineC_.setSampleRate(sr);
        sawA_.setSampleRate(sr); sawB_.setSampleRate(sr);
        sawA_.setWave(Wave::Saw); sawB_.setWave(Wave::Saw);
        reset();
    }

    void reset()
    {
        fdn_.reset(); echo_.reset(); for (auto& c : comb_) c.reset();
        offL_.reset(); offR_.reset(); driftDelay_.reset(); hilbert_.reset();
        toneL_.reset(); toneR_.reset(); pulsBp_.reset();
        walzeLp_.reset(); walzeSubLp_.reset(); for (auto& l : combLp_) l.reset();
        resetVoice();
        active_ = pending_ = settings_.module; fade_ = 1.0f; idle_ = 0;
        level_.snap(settings_.level);
        offTime_.snap(settings_.offbeat);
    }

    // Called once per block before process().
    void setBlock(const SlotSettings& s, float beatSamples)
    {
        settings_ = s;
        if (s.module != pending_) pending_ = s.module;
        level_.setTarget(s.level);
        offTime_.setTarget(s.offbeat * beatSamples);
        if (s.toneHz != lastTone_) { toneL_.set(s.toneHz, 0.12f); toneR_.set(s.toneHz, 0.12f); lastTone_ = s.toneHz; }
        const int m = active_;
        if (m == kVerb) fdn_.set(1.0f, verbT60(s.time), 1600.0f + 2400.0f * s.chr);
        else if (m == kGate) fdn_.set(1.0f, 2.5f, 2200.0f);
        else if (m == kReverse) fdn_.set(1.2f, 0.6f + 3.4f * s.chr, 1800.0f);
        else if (m == kTape) tapeLp_.setCutoff(1400.0f - 800.0f * s.chr, sr_);
        else if (m == kSog) fdn_.set(1.3f, 3.5f, 1400.0f);
        if (m == kPuls) pulsBp_.set(260.0f + 900.0f * s.chr, 0.25f);
        // the decay of the tuned voices, once per block instead of per sample
        if (m == kFund || m == kBeat || m == kWalze) decayK_ = decayCoeff(decaySeconds(s.time));
        else if (m == kDrone) decayK_ = decayCoeff(decaySeconds(s.time) * 1.6f);
        else if (m == kRoll) decayK_ = decayCoeff(0.04f + 0.26f * s.chr);
        beatSamples_ = beatSamples;
    }

    // One sample. pump = groove-pump gain for this sample.
    void process(const SampleCtx& c, float pump, float& outL, float& outR)
    {
        // an empty slot that has finished fading and has no echo left in its offbeat delay costs nothing
        if (active_ == kOff && pending_ == kOff)
        {
            if (idle_ > idleLimit_) { outL = outR = 0.0f; return; }
            ++idle_;
        }
        else idle_ = 0;
        // module switching: fade out, swap, fade in (12 ms each way)
        if (pending_ != active_)
        {
            fade_ -= fadeStep_;
            if (fade_ <= 0.0f)
            {
                fade_ = 0.0f; active_ = pending_;
                resetVoice(); fdn_.reset(); echo_.reset(); driftDelay_.reset(); hilbert_.reset();
                for (auto& cb : comb_) cb.reset();
                setBlock(settings_, beatSamples_);
            }
        }
        else if (fade_ < 1.0f) fade_ = std::fmin(1.0f, fade_ + fadeStep_);

        if (c.hit) onHit(c);
        float l = 0.0f, r = 0.0f;
        if (active_ != kOff) render(c, l, r);
        // offbeat: push the whole slot later by up to half a beat
        // While Offbeat is 0 the delay is skipped; turning it on starts from a cleared line.
        const bool offOn = offTime_.target() > 0.0f || offTime_.isSmoothing();
        if (offOn && !offWasOn_) { offL_.reset(); offR_.reset(); }
        offWasOn_ = offOn;
        const float d = offOn ? offTime_.process() : 0.0f;
        if (isMonoModule(active_))
        {
            // mono modules (l == r): one tone filter and one delay instead of two
            l = toneL_.process(l, SVF::Mode::Lowpass);
            if (offOn) { offL_.write(l); if (d >= 1.0f) l = offL_.readLinear(d); }
            r = l;
        }
        else
        {
            l = toneL_.process(l, SVF::Mode::Lowpass);
            r = toneR_.process(r, SVF::Mode::Lowpass);
            if (offOn) { offL_.write(l); offR_.write(r); if (d >= 1.0f) { l = offL_.readLinear(d); r = offR_.readLinear(d); } }
        }

        const float g = level_.process() * fade_ * (settings_.groove ? pump : 1.0f) * kModuleGain[active_];
        outL = l * g; outR = r * g;
        ++sinceHit_;
    }

    int activeModule() const { return active_; }

private:
    static constexpr int kGrainCap = 6615;   // 150 ms at 44.1 kHz
    static constexpr int kGrains = 8;
    // Output trims so every module sits at a similar loudness (measured with the test kick).
    //                                                  Off   VERB  SOG   PULS  FUND  PULL  BEAT  DRONE
    static constexpr float kModuleGain[kNumModules] = { 0.0f, 1.0f, 2.9f, 1.0f, 2.0f, 0.5f, 2.8f, 2.2f,
    //                                                  KESSEL WALZE DRIFT GRAIN GATE ROLL REVERSE TAPE
                                                        0.55f, 0.42f, 0.8f, 0.73f, 1.3f, 1.6f, 2.4f, 0.58f };

    void resetVoice()
    {
        env_ = 0.0f; swell_ = 0.0f; swellTarget_ = 0.0f; sinceHit_ = 1 << 28; noInput_ = 0;
        sineA_.resetPhase(); sineB_.resetPhase(); sineC_.resetPhase();
        sawA_.resetPhase(); sawB_.resetPhase(0.37f);
        fmFb_ = 0.0f; flip_ = 1.0f; walzePrev_ = 0.0f; walzeEnv_ = 0.0f;
        rotC_ = 1.0f; rotS_ = 0.0f; rotCount_ = 0;
        for (auto& g : grains_) g.active = false;
        grainHave_ = false; capturing_ = false; capPos_ = 0; spawnTimer_ = 0.0f;
        pullLen_ = 1.0f; hold_ = 0.0f;
        gate_ = 0.0f; prevStep_ = -1; rollEnv_ = 0.0f;
        revRec_ = 0; revRecLen_ = 0; revPlay_ = -1; revPlayLen_ = 0; revWait_ = 0; revIdx_ = 0;
        wowPh_ = 0.0f; flutPh_ = 0.0f;
    }

    void onHit(const SampleCtx& c)
    {
        sinceHit_ = 0; hz_ = c.tunedHz; noInput_ = 0;
        switch (active_)
        {
            case kFund: case kBeat: case kDrone: case kWalze:
                env_ = 1.0f;
                sineA_.setFrequency(hz_); sineB_.setFrequency(hz_);
                sineA_.resetPhase(); sineB_.resetPhase(0.25f);
                sawA_.setFrequency(hz_); sawB_.setFrequency(hz_ * (1.0f + 0.03f * settings_.chr));
                break;
            case kPull:
                sineA_.setFrequency(hz_); sineA_.resetPhase(); swell_ = 0.0f;
                pullLen_ = std::fmax(16.0f, pullLength(settings_.time) * beatSamples_);
                break;
            case kSog:
                swell_ = 0.0f;
                break;
            case kGrain:
                captureIdx_ = grainHave_ ? 1 - playIdx_ : 0; capPos_ = 0; capturing_ = true;
                break;
            case kReverse:
            {
                // what was recorded since the last kick plays backwards, timed to end on the next kick
                const int len = clamp((int)(reverseBeats(settings_.time) * beatSamples_), 64, revCap_);
                if (revRecLen_ > 64)
                {
                    revPlay_ = revIdx_; revPlayLen_ = std::min(revRecLen_, len);
                    revPlayPos_ = revPlayLen_ - 1;
                    revWait_ = std::max(0, (int)beatSamples_ - revPlayLen_);
                }
                revIdx_ = 1 - revIdx_; revRec_ = 0; revRecLen_ = 0;
                fdn_.reset();
                break;
            }
            default: break;
        }
    }

    void render(const SampleCtx& c, float& l, float& r)
    {
        const float x = c.x;
        const SlotSettings& s = settings_;
        switch (active_)
        {
            case kVerb:   // classic rumble: driven kick into a dark room, driven again
            {
                const float k = 1.0f + 5.0f * s.chr;
                fdn_.process(fastTanh(x * k) / std::sqrt(k), l, r);
                const float k2 = 1.0f + 4.0f * s.chr;
                l = fastTanh(l * k2) / k2 * 1.6f; r = fastTanh(r * k2) / k2 * 1.6f;
                break;
            }
            case kSog:    // the room's tail swells up over a beat, cut by the next kick
            {
                fdn_.process(x, l, r);
                const float len = std::fmax(1.0f, sogBeats(s.time) * beatSamples_);
                if ((sinceHit_ & 15) == 0)   // the swell curve at control rate (every 16 samples)
                {
                    const float t = std::fmin(1.0f, (float)sinceHit_ / len);
                    swellTarget_ = std::pow(t, 0.7f + 3.3f * s.chr);
                }
                swell_ += 0.02f * (swellTarget_ - swell_);
                l *= swell_; r *= swell_;
                break;
            }
            case kPuls:   // offbeat echo whose feedback runs through drive and a band filter
            {
                const float d = clamp(pulsDivision(s.time) * beatSamples_, 1.0f, (float)echo_.maxDelay() - 1.0f);
                const float y = echo_.readLinear(d);
                const float k = 1.0f + 4.0f * s.chr;
                const float loop = fastTanh(pulsBp_.process(y, SVF::Mode::Bandpass) * k * 2.0f) / std::sqrt(k);
                echo_.write(x + (0.45f + 0.4f * s.chr) * loop);
                l = y; r = loop;
                break;
            }
            case kFund:   // sub sine on the kick's fundamental, decaying
            {
                env_ *= decayK_;
                const float k = 1.0f + 6.0f * s.chr;
                l = r = fastTanh(sineA_.process() * env_ * k) / std::sqrt(k);
                break;
            }
            case kPull:   // sub that swells from silence and lands on the grid
            {
                const float t = (float)sinceHit_ / pullLen_;
                if ((sinceHit_ & 15) == 0) swellTarget_ = t < 1.0f ? std::pow(t, 0.5f + 3.5f * s.chr) : 0.0f;
                swell_ += (t < 1.0f ? 0.01f : 0.004f) * (swellTarget_ - swell_);
                l = r = sineA_.process() * swell_;
                break;
            }
            case kBeat:   // two detuned voices beating; above Char 60 % they turn into a Reese
            {
                env_ *= decayK_;
                const float det = 1.0f + 0.002f + 0.035f * s.chr;
                sineB_.setFrequency(hz_ * det);
                const float sA = sineA_.process(), sB = sineB_.process();
                const float morph = clamp((s.chr - 0.6f) * 2.5f, 0.0f, 1.0f);
                float a = sA, b = sB;
                if (morph > 0.0f) { a += (sawA_.process() * 0.6f - a) * morph; b += (sawB_.process() * 0.6f - b) * morph; }
                l = (a + 0.6f * b) * env_; r = (0.6f * a + b) * env_;
                break;
            }
            case kDrone:  // two-operator FM on the kick's fundamental, carrier feedback
            {
                const bool hold = s.time > 0.98f;
                if (!hold) env_ *= decayK_;
                const float idx = 0.1f + 2.4f * s.chr;
                const float m = sineB_.process();
                const float y = sineA_.process(idx * m * 0.25f + 0.15f * fmFb_);
                fmFb_ = y;
                l = r = y * (hold ? 1.0f : env_);
                break;
            }
            case kKessel: // three echo loops tuned to the kick, saturated; past 100 % they ring on
            {
                const float period = sr_ / std::fmax(hz_, 25.0f);
                static const float mult[3] = { 1.0f, 2.0f, 1.5f };
                float fb = 0.5f + 0.6f * s.time;                          // 50 .. 110 %
                if (++noInput_ > (int)(4.0f * sr_) && fb > 0.97f) fb = 0.97f;   // safety: no kick for 4 s
                const float k = 1.0f + 3.0f * s.chr;
                float sum = 0.0f;
                for (int i = 0; i < 3; ++i)
                {
                    const float d = clamp(period * mult[i], 2.0f, (float)comb_[i].maxDelay() - 1.0f);
                    const float y = comb_[i].readLinear(d);
                    const float loop = fastTanh(combLp_[i].process(y) * k) / k * 1.05f;
                    comb_[i].write(x * 0.4f + fb * loop);
                    sum += y * (i == 1 ? 0.8f : 0.5f);
                }
                l = sum; r = sum;
                if (sinceHit_ < 1) noInput_ = 0;
                break;
            }
            case kWalze:  // rectifier, wavefolder and octave sub on a sustained kick body
            {
                env_ *= decayK_;
                const float body = walzeLp_.process(x) + 0.5f * sineA_.process() * env_;
                walzeEnv_ += 0.01f * (std::fabs(body) - walzeEnv_);
                // octave sub: flip on every positive-going zero crossing
                if (walzePrev_ <= 0.0f && body > 0.0f) flip_ = -flip_;
                walzePrev_ = body;
                const float sub = walzeSubLp_.process(flip_ * walzeEnv_ * 1.5f);
                const float rect = (std::fabs(body) - walzeEnv_) * 1.4f;
                const float k = 1.0f + 6.0f * s.chr;
                // wavefolder: a sine of the driven body (parabolic sine, no libm call per sample)
                const float fold = fastSin01(clamp(body * k, -6.0f, 6.0f) * 0.19099f) * 0.5f;
                l = r = sub + rect * 0.6f + fold;
                break;
            }
            case kDrift:  // single-sideband shift with feedback: the rumble slides up and down
            {
                const float shift = driftHz(s.chr);
                if (rotCount_-- <= 0)
                {
                    const float n = 1.0f / std::sqrt(rotC_ * rotC_ + rotS_ * rotS_);
                    rotC_ *= n; rotS_ *= n; rotCount_ = 64;
                    const float w = 6.2831853f * shift / sr_;
                    stepC_ = std::cos(w); stepS_ = std::sin(w);
                }
                const float d = clamp(0.25f * beatSamples_, 1.0f, (float)driftDelay_.maxDelay() - 1.0f);
                const float back = driftDelay_.readLinear(d);
                float re, im;
                hilbert_.process(x + back, re, im);
                const float up = re * rotC_ - im * rotS_;
                const float down = re * rotC_ + im * rotS_;
                const float c2 = rotC_ * stepC_ - rotS_ * stepS_;
                rotS_ = rotS_ * stepC_ + rotC_ * stepS_; rotC_ = c2;
                driftDelay_.write(fastTanh(up * (0.88f * s.time) * 1.2f));
                l = up; r = down;
                break;
            }
            case kGate:   // the room's tail chopped by a 16-step pattern on the grid
            {
                const float k = 1.8f;
                fdn_.process(fastTanh(x * k) / std::sqrt(k), l, r);
                const int step = (int)c.pos16 & 15;
                const float inStep = c.pos16 - std::floor(c.pos16);
                const float duty = 0.15f + 0.85f * s.chr;
                const float target = ((gatePattern(s.time).steps >> step) & 1u) && inStep < duty ? 1.0f : 0.0f;
                gate_ += gateSmooth_ * (target - gate_);
                l *= gate_ * 1.6f; r *= gate_ * 1.6f;
                break;
            }
            case kRoll:   // a rolling bassline: one short note on every active 16th, tuned to the kick
            {
                const int step = (int)c.pos16 & 15;
                if (step != prevStep_)
                {
                    prevStep_ = step;
                    const int n = rollPattern(s.time).notes[step];
                    if (n != -128)
                    {
                        const float f = hz_ * semitonesToRatio((float)n);
                        sineA_.setFrequency(f); sawA_.setFrequency(f);
                        rollEnv_ = 1.0f;
                    }
                }
                rollEnv_ *= decayK_;
                const float body = sineA_.process() * (1.0f - 0.6f * s.chr) + sawA_.process() * 0.6f * s.chr;
                const float atk = std::fmin(1.0f, (1.0f - rollEnv_) * 400.0f + 0.05f);   // ~1 ms click guard
                l = r = body * rollEnv_ * atk;
                break;
            }
            case kReverse: // the kick's reverb, recorded after each kick and played backwards into the next
            {
                float wl, wr;
                fdn_.process(x, wl, wr);
                const float wet = 0.5f * (wl + wr);
                std::vector<float>& rec = revBuf_[revIdx_];
                if (revRec_ < revCap_) { rec[(size_t)revRec_++] = wet; revRecLen_ = revRec_; }
                if (revPlay_ >= 0)
                {
                    if (revWait_ > 0) --revWait_;
                    else if (revPlayPos_ >= 0)
                    {
                        const float v = revBuf_[revPlay_][(size_t)revPlayPos_];
                        // 5 ms fades at both ends
                        const float fadeLen = 0.005f * sr_;
                        const float done = (float)(revPlayLen_ - 1 - revPlayPos_);
                        const float g = std::fmin(1.0f, std::fmin(done, (float)revPlayPos_) / fadeLen);
                        l = v * g; r = v * g;
                        --revPlayPos_;
                    }
                }
                // a little width: the left channel leads by a few samples
                revWidth_[revWi_] = l; revWi_ = (revWi_ + 1) & 31;
                r = revWidth_[(revWi_ + 8) & 31];
                break;
            }
            case kTape:   // tape echo: wow, flutter and saturation in the loop, the tone darkens with wear
            {
                const float base = clamp(pulsDivision(s.time) * beatSamples_, 64.0f, (float)echo_.maxDelay() - 400.0f);
                wowPh_ += 0.55f / sr_; if (wowPh_ >= 1.0f) wowPh_ -= 1.0f;
                flutPh_ += 6.5f / sr_; if (flutPh_ >= 1.0f) flutPh_ -= 1.0f;
                const float mod = s.chr * (fastSin01(wowPh_) * 0.0035f + fastSin01(flutPh_) * 0.0004f) * sr_;
                const float y = echo_.readLinear(base + mod);
                const float k = 1.0f + 3.0f * s.chr;
                const float loop = tapeHp_.process(tapeLp_.process(fastTanh(y * k) / std::sqrt(k)));
                echo_.write(fastTanh(x * (1.0f + s.chr)) * 0.8f + (0.5f + 0.32f * s.chr) * loop);
                l = y; r = loop;
                break;
            }
            case kGrain:  // freeze 150 ms of kick body, replay it as a cloud of 8 grains
            {
                if (capturing_)
                {
                    grainBuf_[captureIdx_][(size_t)capPos_++] = x;
                    if (capPos_ >= kGrainCap) { capturing_ = false; playIdx_ = captureIdx_; grainHave_ = true; }
                }
                if (!grainHave_) break;
                const float len = grainMs(s.time) * 0.001f * sr_;
                spawnTimer_ -= 1.0f;
                if (spawnTimer_ <= 0.0f)
                {
                    spawnTimer_ = len / 4.0f;   // four grains overlap
                    for (auto& g : grains_) if (!g.active)
                    {
                        const float semis = (rng_.nextFloat() * 2.0f - 1.0f) * 12.0f * s.chr;
                        g.inc = std::pow(2.0f, semis / 12.0f);   // only at grain start
                        g.len = len; g.age = 0.0f; g.active = true;
                        const float span = (float)kGrainCap - 2.0f - len * g.inc;
                        g.pos = span > 0.0f ? rng_.nextFloat() * span : 0.0f;
                        const float pan = 0.5f + (rng_.nextFloat() - 0.5f) * s.chr;
                        g.gl = 1.0f - pan; g.gr = pan;
                        break;
                    }
                }
                const float* buf = grainBuf_[playIdx_].data();
                for (auto& g : grains_)
                {
                    if (!g.active) continue;
                    const int i0 = (int)g.pos; const float f = g.pos - (float)i0;
                    const float smp = (i0 + 1 < kGrainCap) ? buf[i0] + f * (buf[i0 + 1] - buf[i0]) : 0.0f;
                    const float t = g.age / g.len;
                    const float wnd = 4.0f * t * (1.0f - t);
                    l += smp * wnd * g.gl; r += smp * wnd * g.gr;
                    g.pos += g.inc; g.age += 1.0f;
                    if (g.age >= g.len || g.pos >= (float)(kGrainCap - 2)) g.active = false;
                }
                break;
            }
            default: break;
        }
    }

    float decayCoeff(float seconds)
    {
        // cache: the time changes per block at most
        if (seconds != lastDecaySec_) { lastDecaySec_ = seconds; decayK_ = std::exp(-6.9f / (seconds * sr_)); }
        return decayK_;
    }

    struct Grain { float pos = 0, inc = 1, age = 0, len = 1, gl = 0.5f, gr = 0.5f; bool active = false; };

    float sr_ = 44100.0f, beatSamples_ = 22050.0f;
    SlotSettings settings_;
    int active_ = kOff, pending_ = kOff;
    float fade_ = 1.0f, fadeStep_ = 0.001f;
    int idle_ = 0, idleLimit_ = 40000;
    bool offWasOn_ = false;
    Smoother level_, offTime_;
    SVF toneL_, toneR_, pulsBp_;
    DelayLine offL_, offR_, echo_, comb_[3], driftDelay_;
    Fdn fdn_;
    Hilbert hilbert_;
    WavetableSine sineA_, sineB_, sineC_;
    PolyBlepOsc sawA_, sawB_;
    OnePoleLP walzeLp_, walzeSubLp_, combLp_[3];
    std::vector<float> grainBuf_[2];
    std::vector<float> revBuf_[2];
    int revCap_ = 1, revRec_ = 0, revRecLen_ = 0, revPlay_ = -1, revPlayLen_ = 0, revPlayPos_ = -1, revWait_ = 0, revIdx_ = 0;
    float revWidth_[32] = {}; int revWi_ = 0;
    float gate_ = 0, gateSmooth_ = 0, rollEnv_ = 0; int prevStep_ = -1;
    OnePoleHP tapeHp_; OnePoleLP tapeLp_; float wowPh_ = 0, flutPh_ = 0;
    Grain grains_[kGrains];
    Xorshift32 rng_{0x9E3779B9u};

    int sinceHit_ = 1 << 28, noInput_ = 0;
    float hz_ = 55.0f, env_ = 0, swell_ = 0, swellTarget_ = 0, pullLen_ = 1, hold_ = 0, fmFb_ = 0;
    float flip_ = 1, walzePrev_ = 0, walzeEnv_ = 0;
    float rotC_ = 1, rotS_ = 0, stepC_ = 1, stepS_ = 0; int rotCount_ = 0;
    float lastDecaySec_ = -1, decayK_ = 0, lastTone_ = -1;
    bool grainHave_ = false, capturing_ = false; int capPos_ = 0, captureIdx_ = 0, playIdx_ = 0;
    float spawnTimer_ = 0;
};

} // namespace rumble

#endif
