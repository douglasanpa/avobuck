#pragma once
// Management data layer for the DSR2161-class (legacy / no-web) appliance, built on
// the ASMP client. This is the legacy equivalent of the 8030's management.hpp — but
// it only surfaces what firmware 3.0.1.0 actually exposes (see HANDOFF.md
// "Management surface"): the target/server list, the attached IQ modules, and
// read-only appliance/firmware info. Local users and virtual media are NOT exposed
// on this generation and are deliberately absent here so the UI can hide them.
#include "asmp.hpp"
#include <map>
#include <vector>

namespace dsr {

// One switchable target (a server behind an IQ module on a physical port).
struct Target {
    int      index = 0;
    string   name;          // dsrServerTableServerName (writable)
    unsigned port = 0;      // physical input port (1..N)
    unsigned channel = 0;   // cascade switch channel, 0 = direct
    string   ripId;         // IQ module EID serving this target
    int      power = 0;     // dsrServerTablePowerStatus: 1 = off, 2 = on
    int      session = 0;   // dsrServerTableSessionStatus: 1 = idle, 2 = active, 3 = pathBlocked
    bool powered()  const { return power == 2; }
    bool active()   const { return session == 2; }   // a KVM session is live on this target
    bool blocked()  const { return session == 3; }   // no switch path available right now
    // Name defaults to the RIP serial when unset; treat that as "unnamed".
    bool named()    const { return !name.empty() && name != ripId; }
    string label()  const { return named() ? name : ("Port " + std::to_string(port)); }
};

// One attached IQ/SAM module ("RIP" = Remote Interface Pod in the MIB).
struct IqModule {
    int      index = 0;
    unsigned port = 0;
    string   eid;
    int      status = 0;    // dsrRipTableStatus: 1 = offline, 2 = online
    string   bootVersion, appVersion, hwVersion, fpgaVersion;
    bool online() const { return status == 2; }
};

struct ApplianceInfo {
    string name;        // SNMP sysName, e.g. "DSR2161 02-43-A4" — the device's own name
    string model;       // SNMP sysDescr, e.g. "DSR2161 03.00.01.00" (model + firmware)
    string eid, firmware, ip, mask, gateway;
    // A friendly label for titles: the device name, or the model if unnamed.
    string label() const { return !name.empty() ? name : (!model.empty() ? model : "DSR appliance"); }
};

// Opens one authenticated ASMP session and answers management queries over it.
// Cheap to re-create; hold one per management panel and call the refreshers.
class LegacyManagement {
    AsmpClient asmp_;
    using Column = std::map<int, Varbind>;          // row index -> value
    using Table  = std::map<int, Column>;           // column number -> Column

    // Walk a whole table ENTRY (e.g. "...15.1") in one GETNEXT sweep and bucket by
    // column. This firmware's GETNEXT from a bare column OID is unreliable (it can
    // skip single-row columns), so we never walk columns individually — we sweep the
    // entry and split each returned "<entry>.<col>.<row>" OID ourselves.
    Table table(const string& entry) {
        Table t;
        for (auto& v : asmp_.walk(entry)) {
            if (v.oid.size() <= entry.size() + 1) continue;
            string rest = v.oid.substr(entry.size() + 1);   // "<col>.<row>[.<row2>...]"
            size_t dot = rest.find('.');
            if (dot == string::npos) continue;
            int col = std::atoi(rest.substr(0, dot).c_str());
            int row = std::atoi(rest.substr(dot + 1).c_str());
            t[col][row] = v;
        }
        return t;
    }
    static long ival(const Column& m, int i) { auto it = m.find(i); return it == m.end() ? 0 : it->second.as_int(); }
    static string sval(const Column& m, int i) { auto it = m.find(i); return it == m.end() ? string() : it->second.str(); }

public:
    // Numeric OID roots (1.3.6.1.4.1.10418.7 = avocent.dsr), verified live.
    static constexpr const char* SERVER_TABLE = "1.3.6.1.4.1.10418.7.2.1.15.1";
    static constexpr const char* RIP_TABLE    = "1.3.6.1.4.1.10418.7.2.2.2.1";
    static constexpr const char* IMAGE_TABLE  = "1.3.6.1.4.1.10418.7.2.1.27.1";
    static constexpr const char* NAME_COL     = "1.3.6.1.4.1.10418.7.2.1.15.1.5";  // for rename

    LegacyManagement(const string& host, const string& cert, const string& key,
                     const string& user, const string& password, const string& pin,
                     std::atomic<bool>& cancelled)
        : asmp_(host, cert, key, user, password, pin, cancelled) {}

    const string& appliance_key() const { return asmp_.key; }

    std::vector<Target> targets() {
        Table t = table(SERVER_TABLE);
        std::vector<Target> out;
        for (auto& kv : t[1]) {                     // column 1 = index, one entry per row
            int i = kv.first;
            Target g;
            g.index   = int(ival(t[1], i));
            g.name    = sval(t[5], i);
            g.port    = unsigned(ival(t[2], i));
            g.channel = unsigned(ival(t[4], i));
            g.ripId   = sval(t[3], i);
            g.power   = int(ival(t[6], i));
            g.session = int(ival(t[7], i));
            out.push_back(std::move(g));
        }
        return out;
    }

    std::vector<IqModule> modules() {
        Table t = table(RIP_TABLE);
        std::vector<IqModule> out;
        for (auto& kv : t[1]) {
            int i = kv.first;
            IqModule m;
            m.index = int(ival(t[1], i));
            m.port  = unsigned(ival(t[4], i));
            m.eid   = sval(t[5], i);
            m.status = int(ival(t[9], i));
            m.bootVersion = sval(t[13], i);
            m.appVersion  = sval(t[14], i);
            m.hwVersion   = sval(t[15], i);
            m.fpgaVersion = sval(t[16], i);
            out.push_back(std::move(m));
        }
        return out;
    }

    ApplianceInfo appliance() {
        ApplianceInfo a;
        auto first = [&](const string& oid) {
            auto v = asmp_.walk(oid);
            return v.empty() ? string() : (v[0].is_ip() ? v[0].as_ip() : v[0].str());
        };
        a.name    = first("1.3.6.1.2.1.1.5");       // sysName
        a.model   = first("1.3.6.1.2.1.1.1");       // sysDescr (model + firmware)
        a.eid     = first("1.3.6.1.4.1.10418.7.2.1.6");
        a.ip      = first("1.3.6.1.4.1.10418.7.2.1.8");
        a.mask    = first("1.3.6.1.4.1.10418.7.2.1.9");
        a.gateway = first("1.3.6.1.4.1.10418.7.2.1.10");
        Table img = table(IMAGE_TABLE);             // dsrImageFileTable; col 3 = version
        if (!img[3].empty()) a.firmware = img[3].begin()->second.str();
        return a;
    }

    // Rename a target in place (dsrServerTableServerName is writable).
    void rename(int index, const string& name) {
        asmp_.set_str(string(NAME_COL) + "." + std::to_string(index), name);
    }
};

} // namespace dsr
