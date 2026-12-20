#pragma once
// Decide which console family a host is, so avobuck can pick the right client.
//   Web    - DSR x020/x030/8030 generation: HTTPS admin page, APCP on 2068,
//            session tickets from a JNLP launch link.
//   Legacy - DSR2161/dsrx16x/dsrx10 generation: no web page, AVSP login on
//            2068 with username+password, video on 8192. Detected by the
//            absence of the web admin page plus a reachable ADSAP2 service.
#include "appliance.hpp"
#include "legacy_console.hpp"   // LegacyLink / LegacyConfig / legacy_dir
#include <atomic>

namespace dsr {
enum class Family { Web, Legacy };
struct Detected {
    Family family = Family::Web;
    string model;   // e.g. "DSR8030", or "DSR2161-class" for the legacy generation
    string pin;     // sha256//... of the switch public key
};

// Probe the host. Prefers the web admin page (gives an exact model); falls back to
// the legacy AVSP login port (2068), which on a real 2161 completes the RC4-MD5 TLS
// handshake ONLY when the enrolled client certificate is presented — so we probe it
// with the cert from legacy_dir(host) and pin the switch's public key from the reply.
// (3871/ADSAP2 refuses a cert-less handshake and rejects our client cert outright,
// so it is not usable for detection.) Throws if neither family answers.
inline Detected detect(const string& host) {
    try {
        Detected d;
        d.family = Family::Web;
        d.pin = inspect_key(host, &d.model);     // scrapes <title>Avocent DSR####</title>
        return d;
    } catch (const std::exception& web_error) {
        try {
            legacy_ensure_identities(host);   // first use: mint the client identity the probe needs
            auto dir = legacy_dir(host);
            LegacyConfig cfg;
            if (!dir.empty()) { cfg.cert = (dir / "client.crt").string(); cfg.key = (dir / "client.key").string(); }
            if (cfg.cert.empty())
                throw std::runtime_error("could not obtain a client certificate for the legacy probe");
            std::atomic<bool> cancelled{false};
            LegacyLink probe(host, cfg, cancelled, true);   // RC4-MD5 TLS to 2068, presents the cert
            return {Family::Legacy, "DSR2161-class", probe.key};
        } catch (const std::exception& legacy_error) {
            throw std::runtime_error(string("No Avocent console found at this address. Web probe: ") +
                                     web_error.what() + " | Legacy probe: " + legacy_error.what());
        }
    }
}
}
