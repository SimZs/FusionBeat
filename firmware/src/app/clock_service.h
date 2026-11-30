#pragma once

#include <cstdint>

#include "app/localization.h"
#include "hal/hardware_config.h"
#if FUSIONBEAT_HAS_RTC
#include "hal/ds3231_rtc.h"
#endif
#include "net/device_settings.h"
#include "net/saved_wifi.h"

namespace app {

class ClockService final {
public:
    ClockService(net::DeviceSettings& settings, const LocalizationRegistry& languages,
                 net::SavedWifi& wifi)
        : settings_(settings), languages_(languages), wifi_(wifi) {}
    bool begin();

private:
    static void taskEntry(void* context);
    void run();
    void applySettings(const net::DeviceSettingsSnapshot& settings);
    void publishClock(const net::DeviceSettingsSnapshot& settings, bool force = false);
    bool useTwelveHourClock(const net::DeviceSettingsSnapshot& settings) const;
    void restartSntp(const char* server);

    net::DeviceSettings& settings_;
    const LocalizationRegistry& languages_;
    net::SavedWifi& wifi_;
#if FUSIONBEAT_HAS_RTC
    hal::Ds3231Rtc rtc_{};
#endif
    bool rtc_available_ = false;
    bool sntp_started_ = false;
    bool ntp_confirmed_ = false;
    uint32_t applied_revision_ = UINT32_MAX;
    char active_server_[64]{};
    char shown_clock_[9]{};
};

} // namespace app
