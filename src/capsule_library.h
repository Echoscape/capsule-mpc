// capsule_library.h - finds and indexes the sorted IR folder, plus built-in synthetic IRs.
//
// SPDX-License-Identifier: MIT
//
// Folder layout expected (the output of the "IR Sort" tool):
//
//   <root>/<Category>/<Type>/<Pack>/.../file.wav
//
// Categories are matched by name (case-insensitive) to the fixed list kCatNames.
// Within a category: Type = first sub-folder, Pack = second sub-folder, IR = every WAV
// below the pack (recursively). Files sitting directly in a Type go into a pack named
// "(loose)", files directly in a Category into a type named "(loose)".
//
// The root is searched in this order (first one that exists wins):
//   1. <plugin folder>/Content/IRs            (copy "IR - Sorted" in here, or its contents)
//   2. <drive>/IR - Sorted                     (the drive that holds "VST2 Plugins")
//   3. <drive>/_SORTED IRs
//   4. <drive>/IR/IR - Sorted
// and inside the chosen root, a single wrapper folder named "IR - Sorted" or
// "_SORTED IRs" is stepped into automatically.
//
// NOT realtime-safe. Built once on the worker thread; immutable afterwards (read by
// the UI thread for value text only after `ready` is set).

#ifndef CAPSULE_LIBRARY_H
#define CAPSULE_LIBRARY_H

#include "mpc_resources.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

#if !defined(_WIN32)
  #include <dirent.h>
  #include <sys/stat.h>
#endif

namespace capsule {

static const char* const kCatNames[] = {
    "Built-in", "Reverb", "Delay", "FX", "Instrument", "Drone",
    "Places", "Speakers", "Microphone", "Amplifiers", "Misc" };
static constexpr int kNumCats = 11;

struct IREntry
{
    std::string path;      // absolute path ("" for built-ins)
    std::string rel;       // path relative to the library root, or "builtin:<n>"
    std::string name;      // file name without extension
    int builtin = -1;      // index into the built-in generator, or -1
};

struct IRPack { std::string name; std::vector<IREntry> irs; };
struct IRType { std::string name; std::vector<IRPack> packs; };
struct IRCat  { std::vector<IRType> types; };

static const char* const kBuiltinNames[] = {
    "Capsule Plate", "Neo Hall", "Lab Room", "Spring Coil", "Tape Echo", "Psychic Swell",
    "Cab 4x12", "Telephone", "Metal Pipe", "Stadium Slap", "Shimmer Cloud", "Satellite Gate" };
static constexpr int kNumBuiltins = 12;

inline std::string lowerStr(std::string s) { for (char& c : s) c = (char)std::tolower((unsigned char)c); return s; }

inline bool lessNoCase(const std::string& a, const std::string& b) { return lowerStr(a) < lowerStr(b); }

class IRLibrary
{
public:
    IRCat cats[kNumCats];
    std::string root;      // "" when no folder was found
    int fileCount = 0;

    void build()
    {
        for (auto& c : cats) c.types.clear();
        fileCount = 0;
        // built-ins
        IRType t; t.name = "Synthetic";
        IRPack p; p.name = "Capsule Lab";
        for (int i = 0; i < kNumBuiltins; ++i)
        {
            IREntry e; e.name = kBuiltinNames[i]; e.rel = std::string("builtin:") + kBuiltinNames[i]; e.builtin = i;
            p.irs.push_back(e);
        }
        t.packs.push_back(p);
        cats[0].types.push_back(t);

        root = findRoot();
        if (root.empty()) return;
        std::vector<std::string> dirs, files;
        listDir(root, dirs, files);
        for (const std::string& d : dirs)
        {
            const int c = catIndex(d);
            if (c <= 0) continue;
            scanCategory(root + "/" + d, d, cats[c]);
        }
    }

    // Look up an entry by its relative path. Returns false if not found.
    bool find(const std::string& rel, int& c, int& t, int& p, int& i) const
    {
        for (c = 0; c < kNumCats; ++c)
            for (t = 0; t < (int)cats[c].types.size(); ++t)
                for (p = 0; p < (int)cats[c].types[(size_t)t].packs.size(); ++p)
                {
                    const auto& irs = cats[c].types[(size_t)t].packs[(size_t)p].irs;
                    for (i = 0; i < (int)irs.size(); ++i) if (irs[(size_t)i].rel == rel) return true;
                }
        return false;
    }

    // Normalised selector -> index (the parameter value spreads evenly over the list).
    static int pick(float norm, int count)
    {
        if (count <= 1) return 0;
        int k = (int)std::lround(norm * (float)(count - 1));
        return k < 0 ? 0 : (k >= count ? count - 1 : k);
    }
    static float normFor(int index, int count) { return count <= 1 ? 0.0f : (float)index / (float)(count - 1); }

    const IRType* type(int c, float tn) const
    {
        if (c < 0 || c >= kNumCats || cats[c].types.empty()) return nullptr;
        return &cats[c].types[(size_t)pick(tn, (int)cats[c].types.size())];
    }
    const IRPack* pack(int c, float tn, float pn) const
    {
        const IRType* t = type(c, tn);
        if (t == nullptr || t->packs.empty()) return nullptr;
        return &t->packs[(size_t)pick(pn, (int)t->packs.size())];
    }
    const IREntry* entry(int c, float tn, float pn, float in) const
    {
        const IRPack* p = pack(c, tn, pn);
        if (p == nullptr || p->irs.empty()) return nullptr;
        return &p->irs[(size_t)pick(in, (int)p->irs.size())];
    }

private:
    static int catIndex(const std::string& name)
    {
        const std::string l = lowerStr(name);
        for (int i = 0; i < kNumCats; ++i) if (lowerStr(kCatNames[i]) == l) return i;
        return -1;
    }

    static bool isWav(const std::string& n)
    {
        if (n.size() < 5 || n[0] == '.') return false;
        return lowerStr(n.substr(n.size() - 4)) == ".wav";
    }

    static bool isDir(const std::string& p)
    {
#if defined(_WIN32)
        (void)p; return false;
#else
        struct stat st;
        return stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
#endif
    }

    static void listDir(const std::string& path, std::vector<std::string>& dirs, std::vector<std::string>& files)
    {
        dirs.clear(); files.clear();
#if !defined(_WIN32)
        DIR* d = opendir(path.c_str());
        if (d == nullptr) return;
        while (dirent* e = readdir(d))
        {
            const std::string n = e->d_name;
            if (n.empty() || n[0] == '.' || n == "__MACOSX") continue;
            bool dir = false;
  #if defined(DT_DIR)
            if (e->d_type == DT_DIR) dir = true;
            else if (e->d_type == DT_UNKNOWN || e->d_type == DT_LNK) dir = isDir(path + "/" + n);
  #else
            dir = isDir(path + "/" + n);
  #endif
            if (dir) dirs.push_back(n);
            else if (isWav(n)) files.push_back(n);
        }
        closedir(d);
        std::sort(dirs.begin(), dirs.end(), lessNoCase);
        std::sort(files.begin(), files.end(), lessNoCase);
#else
        (void)path;
#endif
    }

    std::string findRoot()
    {
        std::vector<std::string> candidates;
        candidates.push_back(mpc::contentPath("IRs"));
        const std::string pf = mpc::pluginFolder();
        if (!pf.empty())
        {
            // <drive>/VST2 Plugins/<plugin folder>  ->  <drive>
            std::string drive = pf;
            for (int i = 0; i < 2; ++i) { size_t k = drive.find_last_of('/'); if (k == std::string::npos || k == 0) break; drive = drive.substr(0, k); }
            candidates.push_back(drive + "/IR - Sorted");
            candidates.push_back(drive + "/_SORTED IRs");
            candidates.push_back(drive + "/IR/IR - Sorted");
        }
        for (std::string c : candidates)
        {
            if (!isDir(c)) continue;
            std::vector<std::string> dirs, files;
            listDir(c, dirs, files);
            for (const std::string& d : dirs)
            {
                const std::string l = lowerStr(d);
                if (l == "ir - sorted" || l == "_sorted irs") { c = c + "/" + d; break; }
            }
            return c;
        }
        return std::string();
    }

    void collectWavs(const std::string& abs, const std::string& rel, const std::string& prefix, IRPack& pack, int depth)
    {
        if (depth > 8) return;
        std::vector<std::string> dirs, files;
        listDir(abs, dirs, files);
        for (const std::string& f : files)
        {
            IREntry e; e.path = abs + "/" + f; e.rel = rel + "/" + f;
            e.name = prefix + f.substr(0, f.size() - 4);
            pack.irs.push_back(e); ++fileCount;
        }
        for (const std::string& d : dirs)
            collectWavs(abs + "/" + d, rel + "/" + d, prefix + d + " / ", pack, depth + 1);
    }

    void scanCategory(const std::string& abs, const std::string& rel, IRCat& cat)
    {
        std::vector<std::string> dirs, files;
        listDir(abs, dirs, files);
        if (!files.empty())
        {
            IRType t; t.name = "(loose)";
            IRPack p; p.name = "(loose)";
            for (const std::string& f : files)
            {
                IREntry e; e.path = abs + "/" + f; e.rel = rel + "/" + f; e.name = f.substr(0, f.size() - 4);
                p.irs.push_back(e); ++fileCount;
            }
            t.packs.push_back(p); cat.types.push_back(t);
        }
        for (const std::string& td : dirs)
        {
            IRType t; t.name = td;
            std::vector<std::string> pdirs, pfiles;
            listDir(abs + "/" + td, pdirs, pfiles);
            if (!pfiles.empty())
            {
                IRPack p; p.name = "(loose)";
                for (const std::string& f : pfiles)
                {
                    IREntry e; e.path = abs + "/" + td + "/" + f; e.rel = rel + "/" + td + "/" + f; e.name = f.substr(0, f.size() - 4);
                    p.irs.push_back(e); ++fileCount;
                }
                t.packs.push_back(p);
            }
            for (const std::string& pd : pdirs)
            {
                IRPack p; p.name = pd;
                collectWavs(abs + "/" + td + "/" + pd, rel + "/" + td + "/" + pd, "", p, 0);
                if (!p.irs.empty()) t.packs.push_back(p);
            }
            if (!t.packs.empty()) cat.types.push_back(t);
        }
    }
};

// ---------------------------------------------------------------------------
// Built-in synthetic impulse responses (generated, so there is nothing to license).
// ---------------------------------------------------------------------------
struct Lcg
{
    uint32_t s;
    explicit Lcg(uint32_t seed) : s(seed * 2654435761u + 12345u) {}
    float next() { s = s * 1664525u + 1013904223u; return (float)((s >> 8) & 0xFFFFFF) / 8388608.0f - 1.0f; }
};

inline void generateBuiltin(int which, double sr, std::vector<float> out[2])
{
    const float fs = (float)sr;
    auto secs = [&](float s) { return (int)(s * fs); };
    int len = secs(1.0f);
    switch (which)
    {
        case 0: len = secs(2.4f); break;   // plate
        case 1: len = secs(3.2f); break;   // hall
        case 2: len = secs(0.7f); break;   // room
        case 3: len = secs(2.0f); break;   // spring
        case 4: len = secs(3.0f); break;   // tape echo
        case 5: len = secs(2.6f); break;   // swell
        case 6: len = secs(0.06f); break;  // cab
        case 7: len = secs(0.05f); break;  // telephone
        case 8: len = secs(1.6f); break;   // pipe
        case 9: len = secs(2.2f); break;   // stadium
        case 10: len = secs(3.2f); break;  // shimmer
        case 11: len = secs(0.45f); break; // gate
        default: break;
    }
    for (int ch = 0; ch < 2; ++ch)
    {
        std::vector<float>& o = out[ch];
        o.assign((size_t)len, 0.0f);
        Lcg rnd((uint32_t)(which * 7 + ch * 101 + 3));
        float lp = 0.0f, lp2 = 0.0f;
        const float T = (float)len / fs;
        for (int n = 0; n < len; ++n)
        {
            const float t = (float)n / fs;
            const float x = rnd.next();
            float v = 0.0f;
            switch (which)
            {
                case 0: { // bright dense plate: exponential decay, slowly darkening
                    const float damp = 0.15f + 0.8f * (t / T);
                    lp += (1.0f - damp) * (x - lp);
                    v = lp * std::exp(-t * 2.9f); break; }
                case 1: { // hall: soft attack, long dark tail
                    const float env = (1.0f - std::exp(-t * 18.0f)) * std::exp(-t * 2.0f);
                    lp += 0.35f * (x - lp); lp2 += 0.5f * (lp - lp2);
                    v = lp2 * env * 1.6f; break; }
                case 2: { // room: early reflections + short tail
                    v = x * std::exp(-t * 11.0f) * 0.7f;
                    for (int k = 1; k <= 7; ++k) if (n == (int)(fs * 0.0031f * k * (1.0f + 0.37f * (float)ch))) v += 0.8f / (float)k;
                    break; }
                case 3: { // spring: dispersive chirps repeating every ~60 ms
                    const float period = 0.061f;
                    const float ph = std::fmod(t, period) / period;
                    const float chirp = std::sin(6.2831853f * (300.0f + 2600.0f * ph * ph) * std::fmod(t, period));
                    v = (0.55f * chirp + 0.45f * x) * std::exp(-t * 2.2f) * 0.6f; break; }
                case 4: { // tape echo: taps every 375 ms, each darker
                    const int tap = secs(0.375f);
                    const int k = n / tap, r = n % tap;
                    if (r < secs(0.004f)) v = std::pow(0.62f, (float)k) * x * (1.0f - (float)r / (float)secs(0.004f));
                    lp += (0.55f - 0.07f * (float)k) * (v - lp); v = lp * 2.5f; break; }
                case 5: { // reversed swell that peaks near the end
                    const float rt = T - t;
                    lp += 0.4f * (x - lp);
                    v = lp * std::exp(-rt * 2.6f) * (t < T - 0.02f ? 1.0f : (T - t) / 0.02f); break; }
                case 6: { // 4x12 cab: a handful of resonant modes, very short
                    v = std::exp(-t * 160.0f) * (std::sin(6.2831853f * 110.0f * t) * 0.6f + std::sin(6.2831853f * 1800.0f * t) * 0.4f
                        + std::sin(6.2831853f * 3300.0f * t) * 0.25f) + (n == 0 ? 1.0f : 0.0f);
                    lp += 0.45f * (v - lp); v = lp; break; }
                case 7: { // telephone: band-passed click
                    v = std::exp(-t * 300.0f) * std::sin(6.2831853f * 1400.0f * t) + std::exp(-t * 500.0f) * std::sin(6.2831853f * 700.0f * t) * 0.5f; break; }
                case 8: { // metal pipe: strong comb resonance
                    const float f0 = 180.0f + 7.0f * (float)ch;
                    v = std::exp(-t * 3.5f) * (std::sin(6.2831853f * f0 * t) + 0.6f * std::sin(6.2831853f * f0 * 2.76f * t)
                        + 0.4f * std::sin(6.2831853f * f0 * 5.4f * t)) * 0.5f + x * std::exp(-t * 20.0f) * 0.3f; break; }
                case 9: { // stadium: a few big late slaps + diffuse tail
                    v = x * std::exp(-t * 2.6f) * 0.45f;
                    const float slaps[4] = {0.09f, 0.21f, 0.34f, 0.52f};
                    for (int k = 0; k < 4; ++k) if (std::fabs(t - slaps[k] - 0.01f * (float)ch) < 0.0015f) v += x * 1.4f / (float)(k + 1);
                    break; }
                case 10: { // shimmer cloud: tail with octave-up partials
                    lp += 0.25f * (x - lp);
                    const float env = (1.0f - std::exp(-t * 4.0f)) * std::exp(-t * 1.3f);
                    v = env * (lp * 0.8f + 0.12f * std::sin(6.2831853f * 1760.0f * t + (float)ch) + 0.08f * std::sin(6.2831853f * 2637.0f * t)); break; }
                case 11: { // gated: flat dense burst then hard stop
                    lp += 0.5f * (x - lp);
                    v = lp * (t < 0.38f ? 0.8f : std::exp(-(t - 0.38f) * 120.0f)); break; }
                default: break;
            }
            o[(size_t)n] = v;
        }
    }
}

} // namespace capsule

#endif
