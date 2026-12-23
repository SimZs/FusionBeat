#pragma once

#include <cstdint>

#include "app/localization.h"
#include "app/ui_contract.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

namespace net {

class DeviceSettings;

// Key-free Open-Meteo client.  HTTPS and JSON parsing run on a dedicated task,
// so opening the weather page can never block the audio/controller loop.
class WeatherService final {
public:
    explicit WeatherService(DeviceSettings& settings) : settings_(settings) {}

    bool begin();
    bool requestUnits(app::ui_contract::WeatherUnits units);
    bool requestRefresh(bool force = false);
    bool requestLocation(const char* query, const char* country_code);

private:
    enum class RequestKind : uint8_t { Refresh, SetLocation, SetUnits };
    struct Request {
        RequestKind kind = RequestKind::Refresh;
        app::ui_contract::WeatherUnits units = app::ui_contract::WeatherUnits::Automatic;
        bool force = false;
        char query[64]{};
        char country_code[3]{};
    };

    static void taskEntry(void* context);
    bool ensureTask();
    void run();
    void publish(app::TextId status = app::TextId::None);
    void loadConfiguredLocation();
    void handleLocation(const char* query, const char* country_code);
    void handleRefresh(bool force);

    DeviceSettings& settings_;
    QueueHandle_t queue_ = nullptr;
    TaskHandle_t task_ = nullptr;
    app::ui_contract::WeatherState state_{};
    int64_t last_fetch_us_ = 0;
};

} // namespace net
