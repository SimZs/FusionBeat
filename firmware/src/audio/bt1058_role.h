#pragma once

#include <cstdint>
#include <string_view>

namespace audio {

enum class BluetoothModuleRole : uint8_t {
    Unknown,
    Sink,
    Source,
};

// Only trust replies in their own query window. Boot announcements also
// include +PROFILE and +DEVMOD, before the module accepts commands.
class Bt1058RoleProbe {
    using Role = BluetoothModuleRole;
    enum class Query { None, Modcfg, Profile };
    Query pending_ = Query::None;
    bool profile_ = false;
    Role role_ = Role::Unknown;

public:
    constexpr void begin(std::string_view command) {
        pending_ = Query::None;
        if (command == "AT+MODCFG") {
            profile_ = false;
            role_ = Role::Unknown;
            pending_ = Query::Modcfg;
        } else if (command == "AT+PROFILE" && profile_) {
            pending_ = Query::Profile;
        }
    }

    constexpr void receive(std::string_view line) {
        if (pending_ == Query::None) return;
        if (pending_ == Query::Modcfg && line == "ERROR") {
            profile_ = true;
        } else if (pending_ == Query::Modcfg && line.substr(0, 8) == "+MODCFG=") {
            if (line == "+MODCFG=0") role_ = Role::Sink;
            if (line == "+MODCFG=1") role_ = Role::Source;
        } else if (pending_ == Query::Profile && line.substr(0, 9) == "+PROFILE=") {
            if (line == "+PROFILE=171") role_ = Role::Sink;
            if (line == "+PROFILE=339") role_ = Role::Source;
        } else if (line != "OK" && line != "ERROR") {
            return; // unrelated asynchronous notification
        }
        pending_ = Query::None;
    }

    constexpr Role role() const { return role_; }
    constexpr const char* key() const { return profile_ ? "PROFILE" : "MODCFG"; }
    constexpr unsigned value(Role desired) const {
        if (profile_) return desired == Role::Source ? 339U : 171U;
        return desired == Role::Source ? 1U : 0U;
    }
};

} // namespace audio
