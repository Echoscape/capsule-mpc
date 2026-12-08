// Capsule.cpp - ECHOSCAPE Capsule: a 4-slot impulse-response loader with an XY blend grid.
//
// SPDX-License-Identifier: MIT
//
// SIGNAL FLOW
//
//   in --+----------------------------------------------------------(dry)--+
//        |                                                                 |
//        +--> [ partitioned convolution with ONE blended IR ] --(wet)--> MIX --> MASTER --> out
//
//   The blended IR is built on a worker thread:
//
//     slot A IR --render--+
//     slot B IR --render--+--> XY weights (+ level, pan, on) --> width --> FFT partitions
//     slot C IR --render--+                                      |
//     slot D IR --render--+                                      +--> handed to the audio thread,
//                                                                     crossfaded in over ~46 ms
//
//   Each slot's "render" applies pitch, length, the attack/decay points, decay curve, tone,
//   HP/LP, low/high shelf, peak EQ, preverb and predelay directly to the IR (see
//   capsule_render.h). Because all of that is linear, four IRs cost the same CPU as one.
//
// XY GRID: A = top-left, B = top-right, C = bottom-left, D = bottom-right (Y = 1 is the top).
// Weights are bilinear, square-rooted so the blend keeps a steady loudness.
//
// IR LIBRARY: the "IR - Sorted" folder (see capsule_library.h for where it is looked for).
// Each slot picks Category -> Type -> Pack -> IR. Twelve generated IRs ("Built-in") always work.
//
// DISPLAY: 24 read-only "wave" parameters per slot hold the rendered IR's level contour;
// the skin draws them as bars. The worker updates them whenever the slot is re-rendered.

#include "mpc_plugin.h"
#include "dsp/smoother.h"
#include "dsp/wav.h"

#include "capsule_conv.h"
#include "capsule_library.h"
#include "capsule_render.h"

#include <chrono>
#include <cstring>
#include <mutex>
#include <thread>

using namespace capsule;

namespace {

// ---- parameter layout (PERMANENT: append only) --------------------------------------
enum Global { kMaster = 0, kMix, kX, kY, kWidth, kNumGlobals };
enum SlotP {
    sCat = 0, sType, sPack, sIR, sOn, sLevel, sPan, sAttack, sDecayPt, sLength, sDecay, sTone,
    sPitch, sPredelay, sPreverb, sHP, sLP, sLsGain, sLsFreq, sHsGain, sHsFreq, sEqGain, sEqFreq, sEqQ,
    kSlotParams };
constexpr int kSlots = 4;
constexpr int kSlotBase = kNumGlobals;                         // 5
constexpr int kBinBase = kSlotBase + kSlots * kSlotParams;    // 101
constexpr int kTotalParams = kBinBase + kSlots * kBins;       // 197

inline int sp(int slot, int p) { return kSlotBase + slot * kSlotParams + p; }
inline int bp(int slot, int b) { return kBinBase + slot * kBins + b; }

const char kSlotLetter[kSlots] = {'A', 'B', 'C', 'D'};

} // namespace

class Capsule : public mpc::Plugin
{
public:
    static mpc::PluginInfo makeInfo()
    {
        mpc::PluginInfo i;
        i.name = "Capsule";
        i.vendor = "ECHOSCAPE";
        i.uniqueId = MPC_FOURCC('E', 'L', 'K', 'L');   // == "uid" in plugin.json
        i.version = 1000;
        i.isInstrument = false;
        i.numInputs = 2;
        i.numOutputs = 2;
        i.tailSamples = kMaxIR + kPB;
        return i;
    }

    Capsule() : mpc::Plugin(makeInfo())
    {
        using namespace mpc;
        // --- globals ---
        addParam(floatParam("master", "Master", -24.0f, 6.0f, 0.0f, "dB", 1));      // harmless on the param-0 nudge
        addParam(floatParam("mix", "Mix", 0.0f, 100.0f, 35.0f, "%", 0));
        addParam(floatParam("x", "X Morph", 0.0f, 1.0f, 0.5f, "", 2));
        addParam(floatParam("y", "Y Morph", 0.0f, 1.0f, 0.5f, "", 2));
        addParam(floatParam("width", "Width", 0.0f, 200.0f, 100.0f, "%", 0));

        // --- four slots ---
        std::vector<std::string> cats;
        for (int c = 0; c < kNumCats; ++c) cats.push_back(kCatNames[c]);
        const int defIR[kSlots] = {0, 1, 3, 5};
        for (int s = 0; s < kSlots; ++s)
        {
            const char L = kSlotLetter[s];
            auto id = [&](const char* base) { return std::string(1, (char)(L + 32)) + "_" + base; };
            auto nm = [&](const char* base) { return std::string(1, L) + " " + base; };
            auto P = [&](Param p, const char* idBase, const char* name) { p.id = id(idBase); p.name = nm(name); addParam(p); };
            P(choiceParam("", "", cats, 0), "cat", "Category");
            P(floatParam("", "", 0.0f, 1.0f, 0.0f), "type", "Type");
            P(floatParam("", "", 0.0f, 1.0f, 0.0f), "pack", "Pack");
            P(floatParam("", "", 0.0f, 1.0f, (float)defIR[s] / (float)(kNumBuiltins - 1)), "ir", "IR");
            P(boolParam("", "", true), "on", "On");
            P(floatParam("", "", -36.0f, 6.0f, 0.0f, "dB", 1), "level", "Level");
            P(floatParam("", "", -100.0f, 100.0f, 0.0f, "", 0), "pan", "Pan");
            P(floatParam("", "", 0.0f, 100.0f, 0.0f, "%", 0), "attack", "Attack");
            P(floatParam("", "", 0.0f, 100.0f, 100.0f, "%", 0), "decaypt", "Decay Pt");
            P(floatParam("", "", 1.0f, 100.0f, 100.0f, "%", 0), "length", "Length");
            P(logParam("", "", 25.0f, 400.0f, 100.0f, "%", 0), "decay", "Decay");
            P(floatParam("", "", -100.0f, 100.0f, 0.0f, "", 0), "tone", "Tone");
            P(floatParam("", "", -24.0f, 24.0f, 0.0f, "st", 1), "pitch", "Pitch");
            P(floatParam("", "", 0.0f, 500.0f, 0.0f, "ms", 0, 0.5f), "predelay", "Predelay");
            P(floatParam("", "", 0.0f, 100.0f, 0.0f, "%", 0), "preverb", "Preverb");
            P(logParam("", "", 20.0f, 2000.0f, 20.0f, "Hz", 0), "hp", "High Pass");
            P(logParam("", "", 500.0f, 20000.0f, 20000.0f, "Hz", 0), "lp", "Low Pass");
            P(floatParam("", "", -18.0f, 18.0f, 0.0f, "dB", 1), "lsgain", "Lo Shelf");
            P(logParam("", "", 40.0f, 1000.0f, 200.0f, "Hz", 0), "lsfreq", "Lo Shelf Hz");
            P(floatParam("", "", -18.0f, 18.0f, 0.0f, "dB", 1), "hsgain", "Hi Shelf");
            P(logParam("", "", 1000.0f, 16000.0f, 6000.0f, "Hz", 0), "hsfreq", "Hi Shelf Hz");
            P(floatParam("", "", -18.0f, 18.0f, 0.0f, "dB", 1), "eqgain", "EQ Gain");
            P(logParam("", "", 100.0f, 10000.0f, 1000.0f, "Hz", 0), "eqfreq", "EQ Freq");
            P(logParam("", "", 0.3f, 8.0f, 1.0f, "", 2), "eqq", "EQ Q");
        }
        // --- read-only display bins ---
        for (int s = 0; s < kSlots; ++s)
            for (int b = 0; b < kBins; ++b)
            {
                char idb[16], nmb[16];
                std::snprintf(idb, sizeof(idb), "%c_wave%02d", kSlotLetter[s] + 32, b);
                std::snprintf(nmb, sizeof(nmb), "%c Wave %02d", kSlotLetter[s], b + 1);
                Param p = floatParam(idb, nmb, 0.0f, 1.0f, 0.0f, "", 2);
                p.automatable = false;
                addParam(p);
            }
        if (numParams() != kTotalParams) mpc::log("Capsule: parameter count mismatch (%d)", numParams());

        addPrograms();

        // engine + worker
        engine_.init();
        for (auto& s : sets_) s.allocate();
        worker_ = std::thread([this] { workerMain(); });
    }

    ~Capsule() override
    {
        quit_.store(true);
        if (worker_.joinable()) worker_.join();
    }

    void prepare(double sampleRate, int /*maxBlockSize*/) override
    {
        sr_.store(sampleRate);
        master_.setTime(30.0f, sampleRate);
        mix_.setTime(30.0f, sampleRate);
    }

    void reset() override
    {
        engine_.reset();
        master_.snap(dbToGain(get(kMaster)));
        mix_.snap(get(kMix) * 0.01f);
    }

    void process(mpc::ProcessContext& ctx) override
    {
        master_.setTarget(dbToGain(get(kMaster)));
        mix_.setTarget(get(kMix) * 0.01f);
        const float* inL = ctx.inputs[0];
        const float* inR = ctx.numInputs > 1 ? ctx.inputs[1] : ctx.inputs[0];
        float* outL = ctx.outputs[0];
        float* outR = ctx.numOutputs > 1 ? ctx.outputs[1] : ctx.outputs[0];
        for (int i = 0; i < ctx.numFrames; ++i)
        {
            const float dl = inL[i], dr = inR[i];
            float wl, wr;
            engine_.tick(dl, dr, wl, wr);
            const float m = mix_.process(), g = master_.process();
            outL[i] = (dl + (wl - dl) * m) * g;
            outR[i] = (dr + (wr - dr) * m) * g;
        }
    }

    // ---- value text: show names for the browser parameters --------------------------
    bool formatValue(int index, float plain, std::string& out) override
    {
        if (index >= kBinBase) { out = ""; return true; }
        if (index < kSlotBase) return false;
        const int s = (index - kSlotBase) / kSlotParams, p = (index - kSlotBase) % kSlotParams;
        if (p == sPan)
        {
            char b[16];
            if (std::fabs(plain) < 0.5f) std::snprintf(b, sizeof(b), "C");
            else std::snprintf(b, sizeof(b), "%c%d", plain < 0 ? 'L' : 'R', (int)std::lround(std::fabs(plain)));
            out = b; return true;
        }
        if (p != sType && p != sPack && p != sIR) return false;
        if (!libReady_.load(std::memory_order_acquire)) { out = "scanning..."; return true; }
        const int c = getInt(sp(s, sCat));
        const float tn = p == sType ? plain : get(sp(s, sType));
        const float pn = p == sPack ? plain : get(sp(s, sPack));
        const float in = p == sIR ? plain : get(sp(s, sIR));
        std::string name;
        if (p == sType)      { const IRType* t = lib_.type(c, tn); name = t ? t->name : "(empty)"; }
        else if (p == sPack) { const IRPack* k = lib_.pack(c, tn, pn); name = k ? k->name : "(empty)"; }
        else                 { const IREntry* e = lib_.entry(c, tn, pn, in); name = e ? e->name : "(no IRs)"; }
        if (name.size() > 30) name = name.substr(0, 29) + "~";
        out = name;
        return true;
    }

    // ---- extra state: the chosen IR of each slot, by relative path ------------------
    void saveExtraState(std::vector<uint8_t>& out) override
    {
        out.clear();
        out.push_back('C'); out.push_back('P'); out.push_back('S'); out.push_back('1');
        std::string rel[kSlots];
        {
            std::lock_guard<std::mutex> lk(restoreMutex_);
            for (int s = 0; s < kSlots; ++s) rel[s] = restorePending_ ? restoreRel_[s] : std::string();
        }
        if (libReady_.load(std::memory_order_acquire))
            for (int s = 0; s < kSlots; ++s)
                if (rel[s].empty())
                {
                    const IREntry* e = lib_.entry(getInt(sp(s, sCat)), get(sp(s, sType)), get(sp(s, sPack)), get(sp(s, sIR)));
                    if (e) rel[s] = e->rel;
                }
        for (int s = 0; s < kSlots; ++s)
        {
            const size_t n = std::min<size_t>(rel[s].size(), 65535);
            out.push_back((uint8_t)(n & 0xFF)); out.push_back((uint8_t)(n >> 8));
            out.insert(out.end(), rel[s].begin(), rel[s].begin() + (long)n);
        }
    }

    void loadExtraState(const uint8_t* data, size_t size) override
    {
        if (size < 4 || std::memcmp(data, "CPS1", 4) != 0) return;
        size_t pos = 4;
        std::string rel[kSlots];
        for (int s = 0; s < kSlots; ++s)
        {
            if (pos + 2 > size) return;
            const size_t n = (size_t)data[pos] | ((size_t)data[pos + 1] << 8); pos += 2;
            if (pos + n > size) return;
            rel[s].assign(reinterpret_cast<const char*>(data + pos), n); pos += n;
        }
        std::lock_guard<std::mutex> lk(restoreMutex_);
        for (int s = 0; s < kSlots; ++s) restoreRel_[s] = rel[s];
        restorePending_ = true;
    }

private:
    static float dbToGain(float db) { return std::pow(10.0f, db * 0.05f); }

    // ---------------------------------------------------------------------------------
    // Worker thread: scans the library, loads/renders slot IRs, blends, builds spectra.
    // Never touches audio state except through ConvEngine::publish()/reclaim().
    // ---------------------------------------------------------------------------------
    struct SlotState
    {
        const IREntry* entry = nullptr;
        double rate = 0.0;
        std::vector<float> raw[2];
        std::vector<float> ren[2];
        int len = 0;
        SlotShape shape;
        bool rendered = false;
    };

    SlotShape readShape(int s) const
    {
        SlotShape h;
        h.pitch = get(sp(s, sPitch)); h.length = get(sp(s, sLength)); h.attack = get(sp(s, sAttack));
        h.decayPt = get(sp(s, sDecayPt)); h.decay = get(sp(s, sDecay)); h.tone = get(sp(s, sTone));
        h.predelay = get(sp(s, sPredelay)); h.preverb = get(sp(s, sPreverb)); h.hp = get(sp(s, sHP)); h.lp = get(sp(s, sLP));
        h.lsGain = get(sp(s, sLsGain)); h.lsFreq = get(sp(s, sLsFreq)); h.hsGain = get(sp(s, sHsGain)); h.hsFreq = get(sp(s, sHsFreq));
        h.eqGain = get(sp(s, sEqGain)); h.eqFreq = get(sp(s, sEqFreq)); h.eqQ = get(sp(s, sEqQ));
        return h;
    }

    void loadRaw(SlotState& st, const IREntry* e, double fs)
    {
        st.raw[0].clear(); st.raw[1].clear();
        if (e == nullptr) return;
        const int maxRaw = (int)(fs * 6.0);
        if (e->builtin >= 0)
        {
            generateBuiltin(e->builtin, fs, st.raw);
        }
        else
        {
            dsp::WavData w;
            if (!dsp::loadWav(e->path, w) || w.numFrames() == 0) return;
            const int nc = w.numChannels();
            std::vector<float> src0 = w.channels[0];
            std::vector<float> src1 = nc > 1 ? w.channels[1] : w.channels[0];
            if (nc > 2)   // fold extra channels (e.g. 4-channel B-format) into L/R
            {
                for (int c = 2; c < nc; ++c)
                    for (size_t i = 0; i < src0.size(); ++i) { (c % 2 == 0 ? src0 : src1)[i] += w.channels[(size_t)c][i] * 0.5f; }
            }
            const double inRate = w.sampleRate > 0 ? w.sampleRate : fs;
            const size_t maxIn = (size_t)(inRate * 6.0) + 4;
            if (src0.size() > maxIn) { src0.resize(maxIn); src1.resize(maxIn); }
            resampleTo(src0, inRate, fs, maxRaw, st.raw[0]);
            resampleTo(src1, inRate, fs, maxRaw, st.raw[1]);
        }
        // trim trailing near-silence (saves CPU on padded files)
        size_t n = std::min(st.raw[0].size(), st.raw[1].size());
        float peak = 0.0f;
        for (size_t i = 0; i < n; ++i) peak = std::max(peak, std::max(std::fabs(st.raw[0][i]), std::fabs(st.raw[1][i])));
        const float floorv = peak * 0.0005f;   // -66 dB
        while (n > 64 && std::fabs(st.raw[0][n - 1]) < floorv && std::fabs(st.raw[1][n - 1]) < floorv) --n;
        st.raw[0].resize(n); st.raw[1].resize(n);
        normaliseEnergy(st.raw);
    }

    void applyRestore()
    {
        std::string rel[kSlots];
        {
            std::lock_guard<std::mutex> lk(restoreMutex_);
            if (!restorePending_) return;
            for (int s = 0; s < kSlots; ++s) rel[s] = restoreRel_[s];
            restorePending_ = false;
        }
        for (int s = 0; s < kSlots; ++s)
        {
            int c, t, p, i;
            if (rel[s].empty() || !lib_.find(rel[s], c, t, p, i)) continue;
            const IRType& ty = lib_.cats[c].types[(size_t)t];
            set(sp(s, sCat), (float)c);
            setNormalised(sp(s, sType), IRLibrary::normFor(t, (int)lib_.cats[c].types.size()));
            setNormalised(sp(s, sPack), IRLibrary::normFor(p, (int)ty.packs.size()));
            setNormalised(sp(s, sIR), IRLibrary::normFor(i, (int)ty.packs[(size_t)p].irs.size()));
        }
    }

    IRSet* claimSet()
    {
        for (auto& s : sets_)
        {
            int expect = kFree;
            if (s.state.compare_exchange_strong(expect, kWorker)) return &s;
        }
        if (lastPublished_ != nullptr && engine_.reclaim(lastPublished_)) { IRSet* s = lastPublished_; lastPublished_ = nullptr; return s; }
        return nullptr;
    }

    void workerMain()
    {
        lib_.build();
        libReady_.store(true, std::memory_order_release);
        mpc::log("Capsule: IR library %s (%d files)", lib_.root.empty() ? "not found - built-ins only" : lib_.root.c_str(), lib_.fileCount);

        IRSetBuilder builder; builder.init();
        std::vector<float> blend[2];
        blend[0].assign(kMaxIR, 0.0f); blend[1].assign(kMaxIR, 0.0f);
        float lastMix[kSlots * 4 + 3];
        for (float& v : lastMix) v = -12345.0f;
        bool blendDirty = true;
        float bins[kBins];

        while (!quit_.load(std::memory_order_acquire))
        {
            applyRestore();
            const double fs = sr_.load();
            for (int s = 0; s < kSlots && !quit_.load(); ++s)
            {
                SlotState& st = slots_[s];
                const IREntry* e = lib_.entry(getInt(sp(s, sCat)), get(sp(s, sType)), get(sp(s, sPack)), get(sp(s, sIR)));
                bool changed = false;
                if (e != st.entry || fs != st.rate)
                {
                    loadRaw(st, e, fs);
                    st.entry = e; st.rate = fs; changed = true;
                }
                const SlotShape h = readShape(s);
                if (changed || !st.rendered || h != st.shape)
                {
                    st.len = renderSlot(st.raw, fs, h, st.ren, bins);
                    st.shape = h; st.rendered = true; blendDirty = true;
                    for (int b = 0; b < kBins; ++b) setNormalised(bp(s, b), bins[b]);
                }
            }

            // mixing parameters
            float mixNow[kSlots * 4 + 3];
            for (int s = 0; s < kSlots; ++s)
            {
                mixNow[s * 4 + 0] = get(sp(s, sLevel));
                mixNow[s * 4 + 1] = get(sp(s, sPan));
                mixNow[s * 4 + 2] = getBool(sp(s, sOn)) ? 1.0f : 0.0f;
                mixNow[s * 4 + 3] = 0.0f;
            }
            mixNow[kSlots * 4 + 0] = get(kX); mixNow[kSlots * 4 + 1] = get(kY); mixNow[kSlots * 4 + 2] = get(kWidth);
            if (std::memcmp(mixNow, lastMix, sizeof(mixNow)) != 0) blendDirty = true;

            if (blendDirty)
            {
                IRSet* set = claimSet();
                if (set != nullptr)
                {
                    const float x = mixNow[kSlots * 4 + 0], y = mixNow[kSlots * 4 + 1];
                    const float w[kSlots] = { std::sqrt((1 - x) * y), std::sqrt(x * y), std::sqrt((1 - x) * (1 - y)), std::sqrt(x * (1 - y)) };
                    int len = 0;
                    for (int s = 0; s < kSlots; ++s) if (mixNow[s * 4 + 2] > 0.5f && w[s] > 1e-4f) len = std::max(len, slots_[s].len);
                    len = std::min(len, kMaxIR);
                    std::fill(blend[0].begin(), blend[0].begin() + len, 0.0f);
                    std::fill(blend[1].begin(), blend[1].begin() + len, 0.0f);
                    for (int s = 0; s < kSlots; ++s)
                    {
                        if (mixNow[s * 4 + 2] < 0.5f || w[s] <= 1e-4f) continue;
                        const SlotState& st = slots_[s];
                        const float pan = mixNow[s * 4 + 1] * 0.01f;
                        const float g = w[s] * dbToGain(mixNow[s * 4 + 0]);
                        const float gl = g * (pan > 0 ? 1.0f - pan : 1.0f), gr = g * (pan < 0 ? 1.0f + pan : 1.0f);
                        const int n = std::min(st.len, len);
                        for (int i = 0; i < n; ++i) { blend[0][(size_t)i] += gl * st.ren[0][(size_t)i]; blend[1][(size_t)i] += gr * st.ren[1][(size_t)i]; }
                    }
                    const float wd = mixNow[kSlots * 4 + 2] * 0.01f;
                    if (std::fabs(wd - 1.0f) > 1e-3f)
                        for (int i = 0; i < len; ++i)
                        {
                            const float m = 0.5f * (blend[0][(size_t)i] + blend[1][(size_t)i]);
                            const float d = 0.5f * (blend[0][(size_t)i] - blend[1][(size_t)i]) * wd;
                            blend[0][(size_t)i] = m + d; blend[1][(size_t)i] = m - d;
                        }
                    const float* ptr[2] = { blend[0].data(), blend[1].data() };
                    builder.build(*set, ptr, len);
                    engine_.publish(set);
                    lastPublished_ = set;
                    std::memcpy(lastMix, mixNow, sizeof(mixNow));
                    blendDirty = false;
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(15));
        }
    }

    // ---------------------------------------------------------------------------------
    // Built-in programs (they only use the Built-in IRs, so they work without a library)
    // ---------------------------------------------------------------------------------
    std::vector<float> defaults() const
    {
        std::vector<float> v((size_t)kBinBase);
        for (int i = 0; i < kBinBase; ++i) v[(size_t)i] = param(i).def;
        return v;
    }
    static float irNorm(int builtin) { return (float)builtin / (float)(kNumBuiltins - 1); }

    void addPrograms()
    {
        std::vector<float> v = defaults();
        addProgram("Neo Tokyo", v);

        v = defaults();   // A = cab, parked in the A corner, fully wet
        v[kMix] = 100; v[kX] = 0; v[kY] = 1;
        v[(size_t)sp(0, sIR)] = irNorm(6); v[(size_t)sp(0, sHP)] = 80; v[(size_t)sp(0, sLP)] = 7000;
        v[(size_t)sp(1, sIR)] = irNorm(7);
        addProgram("Capsule Cab", v);

        v = defaults();   // reverse swells
        v[kMix] = 45; v[kX] = 0.7f; v[kY] = 0.3f;
        v[(size_t)sp(3, sIR)] = irNorm(5); v[(size_t)sp(3, sPreverb)] = 60;
        v[(size_t)sp(1, sPreverb)] = 100; v[(size_t)sp(1, sPredelay)] = 40;
        v[(size_t)sp(2, sIR)] = irNorm(10);
        addProgram("Psychic Swell", v);

        v = defaults();   // tape echo + spring
        v[kMix] = 40; v[kX] = 0.35f; v[kY] = 0.6f;
        v[(size_t)sp(0, sIR)] = irNorm(4); v[(size_t)sp(0, sLP)] = 5000;
        v[(size_t)sp(1, sIR)] = irNorm(3);
        v[(size_t)sp(2, sIR)] = irNorm(2);
        addProgram("Tape Lab", v);

        v = defaults();   // gated drums
        v[kMix] = 35; v[kX] = 0.8f; v[kY] = 0.8f;
        v[(size_t)sp(0, sIR)] = irNorm(9);
        v[(size_t)sp(1, sIR)] = irNorm(11); v[(size_t)sp(1, sTone)] = 30;
        addProgram("Satellite Gate", v);

        v = defaults();   // pitched metal
        v[kMix] = 50; v[kX] = 0.2f; v[kY] = 0.2f;
        v[(size_t)sp(2, sIR)] = irNorm(8); v[(size_t)sp(2, sPitch)] = -12;
        v[(size_t)sp(3, sIR)] = irNorm(10); v[(size_t)sp(3, sPitch)] = 12;
        addProgram("Pipe Dreams", v);
    }

    ConvEngine engine_;
    IRSet sets_[3];
    IRSet* lastPublished_ = nullptr;   // worker-only
    IRLibrary lib_;
    std::atomic<bool> libReady_{false};
    SlotState slots_[kSlots];          // worker-only
    std::atomic<double> sr_{44100.0};
    std::atomic<bool> quit_{false};
    std::thread worker_;

    std::mutex restoreMutex_;          // UI thread <-> worker only (never the audio thread)
    std::string restoreRel_[kSlots];
    bool restorePending_ = false;

    mpc::dsp::Smoother master_, mix_;
};

MPC_PLUGIN_ENTRY(Capsule)
