#pragma once
// Family-aware console front end: one handle that drives either the 8030 (web /
// APCP) Viewer or the DSR2161 (legacy / AVSP) LegacyViewer, both landing frames
// in the same Picture buffer and taking the same keyboard/mouse Input.
#include "console.hpp"
#include "legacy_console.hpp"   // defines legacy_dir()/legacy_identity() + LegacyConfig
#include "legacy_management.hpp" // ASMP management: targets/modules/appliance
#include "detect.hpp"
#include <atomic>
#include <set>
#include <algorithm>

namespace dsr {

inline LegacyConfig legacy_config(const string& host, const string& pin, const string& user,
                                  const string& password, unsigned port, unsigned cascade = 0,
                                  unsigned accumulate = 1, Accumulator::Mode blend = Accumulator::Add) {
    LegacyConfig c;
    c.pin = pin; c.user = user; c.password = password;
    c.port = port; c.cascade = cascade; c.accumulate = accumulate; c.blend = blend;
    legacy_ensure_identities(host);                  // self-generate on first use
    auto id = legacy_identity(host, "client");       // video/KVM identity
    if (!id.first.empty()) { c.cert = id.first; c.key = id.second; }
    return c;
}

// Everything the management UI shows for a legacy appliance, fetched over one ASMP
// session with the DSView "System" identity (certs/system.{crt,key}).
struct LegacyData {
    ApplianceInfo         appliance;
    std::vector<Target>   targets;
    std::vector<IqModule> modules;
};
inline LegacyData legacy_fetch(const string& host, const string& pin, const string& user,
                               const string& password, std::atomic<bool>& cancel) {
    legacy_ensure_identities(host);                  // self-generate on first use
    auto id = legacy_identity(host, "system");
    if (id.first.empty())
        throw std::runtime_error("Management certificate not found and could not be created");
    LegacyManagement m(host, id.first, id.second, user, password, pin, cancel);
    LegacyData d;
    d.appliance = m.appliance();
    d.targets   = m.targets();
    d.modules   = m.modules();
    // Hide stale targets: the switch keeps a server-table row forever, keyed by IQ
    // serial, so a dongle that was unplugged leaves a ghost row (e.g. an old module
    // once on a port that now has a different, live one). The 8030/web path never
    // shows these because the appliance only returns live ports; mirror that here by
    // dropping any target whose serving IQ is not currently online. Targets with no
    // ripId are kept (defensive: cascade/virtual entries have no single IQ).
    std::set<string> online;
    for (const auto& mod : d.modules)
        if (mod.online() && !mod.eid.empty()) online.insert(mod.eid);
    d.targets.erase(std::remove_if(d.targets.begin(), d.targets.end(),
                        [&](const Target& t) {
                            return !t.ripId.empty() && !online.count(t.ripId);
                        }),
                    d.targets.end());
    return d;
}

// Rename a target (writes dsrServerTableServerName over ASMP). Empty name clears it.
inline void legacy_rename(const string& host, const string& pin, const string& user,
                          const string& password, int index, const string& name,
                          std::atomic<bool>& cancel) {
    legacy_ensure_identities(host);                  // self-generate on first use
    auto id = legacy_identity(host, "system");
    if (id.first.empty())
        throw std::runtime_error("Management certificate not found and could not be created");
    LegacyManagement m(host, id.first, id.second, user, password, pin, cancel);
    m.rename(index, name);
}

// Live video-enhancement steps the in-session button cycles through (legacy only).
// "Stack" = Add (sums captures to lift a dim/thin analog signal); "Avg" = Average
// (denoises without changing brightness). Toggling lets the operator compare on the
// same screen. Shared by both the GTK and Win32 viewer windows.
struct EnhanceStep { unsigned depth; Accumulator::Mode mode; bool sharpen; const char* label; };
inline const EnhanceStep enhanceSteps[] = {
    {1, Accumulator::Add,     false, "Enhance: Off"},
    {2, Accumulator::Add,     false, "Stack x2"},
    {2, Accumulator::Add,     true,  "Stack x2+Sharp"},
    {3, Accumulator::Add,     false, "Stack x3"},
    {3, Accumulator::Add,     true,  "Stack x3+Sharp"},
    {1, Accumulator::Add,     true,  "Sharpen"},
    {2, Accumulator::Average, false, "Avg x2"},
};
inline constexpr int enhanceStepCount = int(sizeof(enhanceSteps) / sizeof(enhanceSteps[0]));

// Holds exactly one backend once started. The methods used by the viewer window
// (input, take, live, media, mount, close) forward to whichever is live.
class AnyViewer {
    std::unique_ptr<Viewer> web_;
    std::unique_ptr<LegacyViewer> legacy_;
    Input idle_;                 // returned before a backend is started
public:
    void start_web(const string& host, const string& key, const Ticket& t) {
        web_ = std::make_unique<Viewer>();
        web_->start(host, key, t);
    }
    void start_legacy(const string& host, LegacyConfig cfg) {
        legacy_ = std::make_unique<LegacyViewer>();
        legacy_->start(host, std::move(cfg));
    }
    Input& input() { if (web_) return web_->input; if (legacy_) return legacy_->input; return idle_; }
    std::shared_ptr<Picture> take(string& m) {
        if (web_) return web_->take(m);
        if (legacy_) return legacy_->take(m);
        m = "Closed"; return {};
    }
    bool live() const { return web_ ? web_->live() : legacy_ ? legacy_->live() : false; }
    bool can_enhance() const { return web_ || legacy_; }                   // frame stacking: both ADCs
    void set_enhance(unsigned depth, Accumulator::Mode mode, bool sharpen) {
        if (web_) web_->set_enhance(depth, mode, sharpen);
        if (legacy_) legacy_->set_enhance(depth, mode, sharpen);
    }
    bool can_mount() const { return web_ && web_->can_mount(); }           // virtual media: 8030 only
    void mount(const fs::path& p) { if (web_) web_->mount(p); }
    bool media_active() const { return web_ && web_->media.active; }
    void media_detach() { if (web_) web_->media.detach(); }
    void close() { if (web_) web_->close(); if (legacy_) legacy_->close(); }
};
}
