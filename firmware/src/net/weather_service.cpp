#include "net/weather_service.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <iterator>

#include "app/event_bus.h"
#include "app/country_codes.h"
#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/task.h"
#include "net/device_settings.h"

namespace {
constexpr char kTag[] = "fusionbeat_weather";
constexpr size_t kMaximumJsonBytes = 12 * 1024;
constexpr int64_t kCacheLifetimeUs = 15 * 60 * 1000000LL;
constexpr TickType_t kAutomaticInitialDelay = pdMS_TO_TICKS(10000);
constexpr TickType_t kAutomaticRefreshInterval =
    pdMS_TO_TICKS(6ULL * 60ULL * 60ULL * 1000ULL);
constexpr TickType_t kAutomaticRetryIntervals[] = {
    pdMS_TO_TICKS(30ULL * 1000ULL),
    pdMS_TO_TICKS(2ULL * 60ULL * 1000ULL),
    pdMS_TO_TICKS(10ULL * 60ULL * 1000ULL),
    pdMS_TO_TICKS(60ULL * 60ULL * 1000ULL),
};

struct JsonResponse {
    char* data = nullptr;
    size_t length = 0;
};

void release(JsonResponse& response) {
    if (response.data) heap_caps_free(response.data);
    response = {};
}

bool fetchJson(const char* url, JsonResponse& response) {
    release(response);
    auto* body = static_cast<char*>(heap_caps_malloc(
        kMaximumJsonBytes + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!body) return false;

    esp_http_client_config_t config{};
    config.url = url;
    config.timeout_ms = 8000;
    config.buffer_size = 2048;
    config.disable_auto_redirect = false;
    esp_http_client_handle_t client = esp_http_client_init(&config);
    bool success = false;
    if (client) {
        esp_http_client_set_header(client, "Accept", "application/json");
        esp_http_client_set_header(client, "Accept-Encoding", "identity");
        const esp_err_t opened = esp_http_client_open(client, 0);
        if (opened == ESP_OK) {
            const int64_t length = esp_http_client_fetch_headers(client);
            const int status = esp_http_client_get_status_code(client);
            if (status == 200 && length <= static_cast<int64_t>(kMaximumJsonBytes)) {
                // Give ESP-IDF the complete destination capacity in one read.
                // With a 1024-byte slice, its chunk parser can report the first
                // HTTP chunk as complete and leave a larger JSON document
                // truncated exactly at that boundary.
                const int bytes = esp_http_client_read_response(
                    client, body, static_cast<int>(kMaximumJsonBytes));
                const size_t used = bytes > 0
                    ? static_cast<size_t>(bytes) : 0;
                body[used] = '\0';
                const bool complete =
                    esp_http_client_is_complete_data_received(client);
                success = used != 0 && complete;
                if (success) {
                    response.data = body;
                    response.length = used;
                    body = nullptr;
                } else {
                    ESP_LOGW(kTag,
                             "Open-Meteo response incomplete: bytes=%u "
                             "length=%lld complete=%u",
                             static_cast<unsigned>(used),
                             static_cast<long long>(length),
                             static_cast<unsigned>(complete));
                }
            } else {
                ESP_LOGW(kTag, "Open-Meteo HTTP=%d length=%lld", status,
                         static_cast<long long>(length));
            }
            esp_http_client_close(client);
        } else {
            ESP_LOGW(kTag, "Open-Meteo connection failed: %s",
                     esp_err_to_name(opened));
        }
        esp_http_client_cleanup(client);
    } else {
        ESP_LOGW(kTag, "Open-Meteo client allocation failed");
    }
    if (body) heap_caps_free(body);
    return success;
}

bool urlEncode(const char* source, char* destination, size_t capacity) {
    if (!source || !destination || !capacity) return false;
    constexpr char kHex[] = "0123456789ABCDEF";
    size_t used = 0;
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(source);
         *p; ++p) {
        const bool unreserved = (*p >= 'a' && *p <= 'z') ||
            (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') ||
            *p == '-' || *p == '_' || *p == '.' || *p == '~';
        const size_t needed = unreserved ? 1 : 3;
        if (used + needed >= capacity) return false;
        if (unreserved) destination[used++] = static_cast<char>(*p);
        else {
            destination[used++] = '%';
            destination[used++] = kHex[*p >> 4];
            destination[used++] = kHex[*p & 0x0f];
        }
    }
    destination[used] = '\0';
    return used != 0;
}

const cJSON* objectItem(const cJSON* object, const char* name) {
    return object ? cJSON_GetObjectItemCaseSensitive(object, name) : nullptr;
}

bool numberValue(const cJSON* object, const char* name, double& value) {
    const cJSON* item = objectItem(object, name);
    if (!cJSON_IsNumber(item)) return false;
    value = item->valuedouble;
    return std::isfinite(value);
}

bool arrayNumber(const cJSON* object, const char* name, int index,
                 double& value) {
    const cJSON* array = objectItem(object, name);
    const cJSON* item = cJSON_IsArray(array)
        ? cJSON_GetArrayItem(array, index) : nullptr;
    if (!cJSON_IsNumber(item)) return false;
    value = item->valuedouble;
    return std::isfinite(value);
}

const char* arrayString(const cJSON* object, const char* name, int index) {
    const cJSON* array = objectItem(object, name);
    const cJSON* item = cJSON_IsArray(array)
        ? cJSON_GetArrayItem(array, index) : nullptr;
    return cJSON_IsString(item) ? item->valuestring : nullptr;
}

int16_t tenths(double value) {
    return static_cast<int16_t>(std::clamp<long>(
        std::lround(value * 10.0), -32768L, 32767L));
}

uint8_t percent(double value) {
    return static_cast<uint8_t>(std::clamp<long>(std::lround(value), 0L, 100L));
}

uint16_t unsignedTenths(double value) {
    return static_cast<uint16_t>(std::clamp<long>(
        std::lround(value * 10.0), 0L, 65535L));
}

// Converts Open-Meteo's local ISO-8601 value to UTC without changing the
// process-wide TZ used by the clock service. The API supplies the location's
// UTC offset separately when timezone=auto is selected.
int64_t daysFromCivil(int year, unsigned month, unsigned day) {
    year -= month <= 2;
    const int era = (year >= 0 ? year : year - 399) / 400;
    const unsigned year_of_era = static_cast<unsigned>(year - era * 400);
    const unsigned shifted_month = month > 2 ? month - 3U : month + 9U;
    const unsigned day_of_year =
        (153U * shifted_month + 2U) / 5U +
        day - 1U;
    const unsigned day_of_era = year_of_era * 365U + year_of_era / 4U -
        year_of_era / 100U + day_of_year;
    return static_cast<int64_t>(era) * 146097LL +
        static_cast<int64_t>(day_of_era) - 719468LL;
}

bool parseLocalIsoEpoch(const char* iso, int32_t utc_offset_seconds,
                        uint32_t& epoch) {
    int year = 0;
    unsigned month = 0;
    unsigned day = 0;
    unsigned hour = 0;
    unsigned minute = 0;
    if (!iso || std::sscanf(iso, "%4d-%2u-%2uT%2u:%2u", &year, &month, &day,
                            &hour, &minute) != 5 ||
        year < 1970 || month < 1 || month > 12 || day < 1 || day > 31 ||
        hour > 23 || minute > 59) return false;
    const int64_t value = daysFromCivil(year, month, day) * 86400LL +
        static_cast<int64_t>(hour) * 3600LL +
        static_cast<int64_t>(minute) * 60LL - utc_offset_seconds;
    if (value <= 0 || value > UINT32_MAX) return false;
    epoch = static_cast<uint32_t>(value);
    return true;
}

bool parseForecast(const JsonResponse& response,
                   app::ui_contract::WeatherState& state) {
    cJSON* root = cJSON_ParseWithLength(response.data, response.length);
    if (!root) return false;
    const cJSON* current = objectItem(root, "current");
    const cJSON* daily = objectItem(root, "daily");
    double temperature = 0;
    double apparent = 0;
    double humidity = 0;
    double code = 0;
    double is_day = 1;
    double wind = 0;
    double pressure = 0;
    double utc_offset = 0;
    bool okay = cJSON_IsObject(current) && cJSON_IsObject(daily) &&
        numberValue(root, "utc_offset_seconds", utc_offset) &&
        numberValue(current, "temperature_2m", temperature) &&
        numberValue(current, "apparent_temperature", apparent) &&
        numberValue(current, "relative_humidity_2m", humidity) &&
        numberValue(current, "weather_code", code) &&
        numberValue(current, "is_day", is_day) &&
        numberValue(current, "wind_speed_10m", wind) &&
        numberValue(current, "pressure_msl", pressure);
    if (okay) {
        state.current_tenths_c = tenths(temperature);
        state.apparent_tenths_c = tenths(apparent);
        state.current_humidity_percent = percent(humidity);
        state.current_condition_code = static_cast<uint16_t>(
            std::clamp<long>(std::lround(code), 0L, 999L));
        state.current_is_day = is_day >= 0.5;
        state.wind_tenths_kmh = unsignedTenths(wind);
        state.pressure_tenths_hpa = unsignedTenths(pressure);
        double surface = 0;
        state.surface_tenths_hpa = numberValue(current, "surface_pressure", surface)
            ? unsignedTenths(surface) : state.pressure_tenths_hpa;
    }
    for (int index = 0; okay && index < 5; ++index) {
        const char* date = arrayString(daily, "time", index);
        const char* sunrise = arrayString(daily, "sunrise", index);
        const char* sunset = arrayString(daily, "sunset", index);
        double minimum = 0;
        double maximum = 0;
        double daily_humidity = 0;
        double daily_code = 0;
        uint32_t sunrise_epoch = 0;
        uint32_t sunset_epoch = 0;
        const int32_t utc_offset_seconds = static_cast<int32_t>(std::clamp<long>(
            std::lround(utc_offset), -86400L, 86400L));
        okay = date && std::strlen(date) == 10 &&
            parseLocalIsoEpoch(sunrise, utc_offset_seconds, sunrise_epoch) &&
            parseLocalIsoEpoch(sunset, utc_offset_seconds, sunset_epoch) &&
            sunrise_epoch < sunset_epoch &&
            arrayNumber(daily, "temperature_2m_min", index, minimum) &&
            arrayNumber(daily, "temperature_2m_max", index, maximum) &&
            arrayNumber(daily, "relative_humidity_2m_mean", index,
                        daily_humidity) &&
            arrayNumber(daily, "weather_code", index, daily_code);
        if (!okay) break;
        auto& day = state.days[index];
        std::snprintf(day.date, sizeof(day.date), "%s", date);
        day.sunrise_epoch = sunrise_epoch;
        day.sunset_epoch = sunset_epoch;
        day.minimum_tenths_c = tenths(minimum);
        day.maximum_tenths_c = tenths(maximum);
        day.humidity_percent = percent(daily_humidity);
        day.condition_code = static_cast<uint16_t>(
            std::clamp<long>(std::lround(daily_code), 0L, 999L));
    }
    cJSON_Delete(root);
    return okay;
}

struct GeocodedLocation {
    app::ui_contract::WeatherUnits region = app::ui_contract::WeatherUnits::Metric;
    int32_t latitude_e6 = 0;
    int32_t longitude_e6 = 0;
    char label[64]{};
    char timezone[40]{};
};

bool numericLocationQuery(const char* query) {
    bool has_digit = false;
    if (!query) return false;
    for (const unsigned char* cursor =
             reinterpret_cast<const unsigned char*>(query); *cursor; ++cursor) {
        if (*cursor >= '0' && *cursor <= '9') {
            has_digit = true;
        } else if (*cursor != ' ' && *cursor != '-') {
            return false;
        }
    }
    return has_digit;
}

bool parseLocation(const JsonResponse& response, const char* preferred_timezone,
                   bool require_preferred_timezone,
                   GeocodedLocation& location) {
    cJSON* root = cJSON_ParseWithLength(response.data, response.length);
    if (!root) return false;
    const cJSON* results = objectItem(root, "results");
    const cJSON* selected = cJSON_IsArray(results)
        ? cJSON_GetArrayItem(results, 0) : nullptr;
    bool timezone_matched = false;
    if (cJSON_IsArray(results) && preferred_timezone && preferred_timezone[0]) {
        const int result_count = cJSON_GetArraySize(results);
        for (int index = 0; index < result_count; ++index) {
            const cJSON* candidate = cJSON_GetArrayItem(results, index);
            const cJSON* candidate_timezone = objectItem(candidate, "timezone");
            if (cJSON_IsString(candidate_timezone) &&
                std::strcmp(candidate_timezone->valuestring,
                            preferred_timezone) == 0) {
                selected = candidate;
                timezone_matched = true;
                break;
            }
        }
    }
    if (require_preferred_timezone && !timezone_matched) {
        cJSON_Delete(root);
        return false;
    }
    const cJSON* name = objectItem(selected, "name");
    const cJSON* admin = objectItem(selected, "admin1");
    const cJSON* iso = objectItem(selected, "country_code");
    if (cJSON_IsString(iso)) location.region = app::ui_contract::countryUnits(iso->valuestring);
    const cJSON* country = objectItem(selected, "country");
    const cJSON* timezone = objectItem(selected, "timezone");
    double latitude = 0;
    double longitude = 0;
    bool okay = cJSON_IsObject(selected) && cJSON_IsString(name) &&
        cJSON_IsString(timezone) && numberValue(selected, "latitude", latitude) &&
        numberValue(selected, "longitude", longitude) && latitude >= -90.0 &&
        latitude <= 90.0 && longitude >= -180.0 && longitude <= 180.0;
    if (okay) {
        const char* area = cJSON_IsString(admin) && admin->valuestring[0]
            ? admin->valuestring
            : cJSON_IsString(country) ? country->valuestring : "";
        if (area[0] && std::strcmp(area, name->valuestring) != 0) {
            std::snprintf(location.label, sizeof(location.label), "%s, %s",
                          name->valuestring, area);
        } else {
            std::snprintf(location.label, sizeof(location.label), "%s",
                          name->valuestring);
        }
        std::snprintf(location.timezone, sizeof(location.timezone), "%s",
                      timezone->valuestring);
        location.latitude_e6 = static_cast<int32_t>(
            std::lround(latitude * 1000000.0));
        location.longitude_e6 = static_cast<int32_t>(
            std::lround(longitude * 1000000.0));
        okay = location.label[0] && location.timezone[0];
    }
    cJSON_Delete(root);
    return okay;
}
} // namespace

namespace net {

bool WeatherService::begin() {
    if (!queue_) queue_ = xQueueCreate(3, sizeof(Request));
    if (!queue_) return false;
    // Reserve the worker stack before the audio and Bluetooth services
    // fragment internal RAM. The worker also persists a newly resolved
    // location to LittleFS, therefore its stack must remain internal while
    // the flash cache is temporarily disabled. The task publishes the
    // persisted location once,
    // then blocks on its queue. It performs no background network request in
    // manual theme mode; automatic day/night mode refreshes sunrise/sunset on
    // its own so theme switching does not depend on opening the weather page.
    if (ensureTask()) return true;
    vQueueDelete(queue_);
    queue_ = nullptr;
    return false;
}

bool WeatherService::ensureTask() {
    if (task_) return true;
    const BaseType_t result = xTaskCreatePinnedToCore(
        taskEntry, "weather", 7 * 1024, this, 2, &task_, 1);
    if (result == pdPASS) {
        ESP_LOGI(kTag, "worker reserved before audio startup");
        return true;
    }
    ESP_LOGE(kTag,
             "worker allocation failed: internal=%u largest=%u",
             static_cast<unsigned>(heap_caps_get_free_size(
                 MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
             static_cast<unsigned>(heap_caps_get_largest_free_block(
                 MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)));
    task_ = nullptr;
    return false;
}

bool WeatherService::requestUnits(app::ui_contract::WeatherUnits units) {
    if (!queue_ || !ensureTask()) return false;
    Request request{};
    request.kind = RequestKind::SetUnits;
    request.units = units;
    return xQueueSend(queue_, &request, 0) == pdTRUE;
}

bool WeatherService::requestRefresh(bool force) {
    if (!queue_ || !ensureTask()) return false;
    Request request{};
    request.kind = RequestKind::Refresh;
    request.force = force;
    return xQueueSend(queue_, &request, 0) == pdTRUE;
}

bool WeatherService::requestLocation(const char* query,
                                     const char* country_code) {
    if (!queue_ || !validWeatherQuery(query) ||
        !app::validWeatherCountryCode(country_code) || !ensureTask()) return false;
    Request request{};
    request.kind = RequestKind::SetLocation;
    std::snprintf(request.query, sizeof(request.query), "%s", query);
    std::snprintf(request.country_code, sizeof(request.country_code), "%s",
                  country_code ? country_code : "");
    return xQueueSend(queue_, &request, 0) == pdTRUE;
}

void WeatherService::taskEntry(void* context) {
    static_cast<WeatherService*>(context)->run();
}

void WeatherService::loadConfiguredLocation() {
    const DeviceSettingsSnapshot settings = settings_.snapshot();
    state_.configured = settings.weather_configured;
    state_.units = settings.weather_units;
    state_.region = settings.weather_country_code[0]
        ? app::ui_contract::countryUnits(settings.weather_country_code)
        : settings.weather_region;
    std::snprintf(state_.query, sizeof(state_.query), "%s",
                  settings.weather_query);
    std::snprintf(state_.country_code, sizeof(state_.country_code), "%s",
                  settings.weather_country_code);
    std::snprintf(state_.location, sizeof(state_.location), "%s",
                  settings.weather_location);
    std::snprintf(state_.timezone, sizeof(state_.timezone), "%s",
                  settings.weather_time_zone);
}

void WeatherService::publish(app::TextId status) {
    app::UiEvent event{};
    event.kind = app::UiEventKind::WeatherChanged;
    event.weather = state_;
    event.text_id = status;
    app::post_ui(event);
}

void WeatherService::handleLocation(const char* query,
                                    const char* country_code) {
    state_.settings_busy = true;
    std::snprintf(state_.query, sizeof(state_.query), "%s", query);
    publish(app::TextId::WeatherLocationSearching);

    char encoded[3 * 64 + 1]{};
    char url[384]{};
    JsonResponse response{};
    GeocodedLocation location{};
    const DeviceSettingsSnapshot current_settings = settings_.snapshot();
    const char* language = settings_.languageCode();
    const char* api_language = language && std::strcmp(language, "hu") == 0
        ? "hu" : "en";
    bool okay = urlEncode(query, encoded, sizeof(encoded));
    if (okay) {
        if (country_code && country_code[0]) {
            std::snprintf(url, sizeof(url),
                "http://geocoding-api.open-meteo.com/v1/search?name=%s&count=10&language=%s&format=json&countryCode=%s",
                encoded, api_language, country_code);
        } else {
            std::snprintf(url, sizeof(url),
                "http://geocoding-api.open-meteo.com/v1/search?name=%s&count=10&language=%s&format=json",
                encoded, api_language);
        }
        okay = fetchJson(url, response) &&
            parseLocation(response, current_settings.time_zone,
                          numericLocationQuery(query) &&
                              (!country_code || !country_code[0]),
                          location);
    }
    release(response);
    if (okay) {
        okay = settings_.setWeatherLocation(
            query, country_code, location.label, location.latitude_e6,
            location.longitude_e6, location.timezone, location.region);
    }
    state_.settings_busy = false;
    if (!okay) {
        loadConfiguredLocation();
        publish(app::TextId::WeatherLocationNotFound);
        ESP_LOGW(kTag, "location lookup failed: country=%s query=%s",
                 country_code && country_code[0] ? country_code : "auto", query);
        return;
    }
    state_ = {};
    loadConfiguredLocation();
    publish(app::TextId::WeatherLocationSaved);
    ESP_LOGI(kTag, "location resolved: country=%s location=%s",
             state_.country_code[0] ? state_.country_code : "auto",
             state_.location);
    const DeviceSettingsSnapshot settings = settings_.snapshot();
    if (settings.automatic_theme || settings.automatic_brightness) {
        handleRefresh(true);
    }
}

void WeatherService::handleRefresh(bool force) {
    loadConfiguredLocation();
    if (!state_.configured) {
        state_.load_state = app::ui_contract::WeatherLoadState::Idle;
        publish(app::TextId::WeatherConfigure);
        return;
    }
    const int64_t now_us = esp_timer_get_time();
    if (!force && state_.updated_epoch != 0 && last_fetch_us_ != 0 &&
        now_us - last_fetch_us_ < kCacheLifetimeUs) {
        publish();
        return;
    }

    const app::ui_contract::WeatherState previous = state_;
    state_.load_state = app::ui_contract::WeatherLoadState::Loading;
    publish(app::TextId::WeatherLoading);

    const DeviceSettingsSnapshot settings = settings_.snapshot();
    char url[640]{};
    std::snprintf(url, sizeof(url),
        "http://api.open-meteo.com/v1/forecast?latitude=%.6f&longitude=%.6f&current=temperature_2m,relative_humidity_2m,apparent_temperature,weather_code,is_day,wind_speed_10m,pressure_msl,surface_pressure&daily=weather_code,temperature_2m_max,temperature_2m_min,relative_humidity_2m_mean,sunrise,sunset&timezone=auto&forecast_days=5",
        static_cast<double>(settings.weather_latitude_e6) / 1000000.0,
        static_cast<double>(settings.weather_longitude_e6) / 1000000.0);
    JsonResponse response{};
    app::ui_contract::WeatherState next = state_;
    const bool fetched = fetchJson(url, response);
    const bool parsed = fetched && parseForecast(response, next);
    const bool okay = fetched && parsed;
    const size_t response_bytes = response.length;
    release(response);
    if (okay) {
        next.load_state = app::ui_contract::WeatherLoadState::Ready;
        next.updated_epoch = static_cast<uint32_t>(std::time(nullptr));
        state_ = next;
        last_fetch_us_ = now_us;
        publish();
        ESP_LOGI(kTag, "forecast ready: %s, code=%u, %.1f C",
                 state_.location,
                 static_cast<unsigned>(state_.current_condition_code),
                 static_cast<double>(state_.current_tenths_c) / 10.0);
    } else {
        state_ = previous;
        state_.load_state = state_.updated_epoch
            ? app::ui_contract::WeatherLoadState::Stale
            : app::ui_contract::WeatherLoadState::Error;
        publish(state_.updated_epoch ? app::TextId::WeatherStale
                                     : app::TextId::WeatherError);
        ESP_LOGW(kTag,
                 "forecast request failed for %s: fetched=%u parsed=%u "
                 "bytes=%u",
                 state_.location, static_cast<unsigned>(fetched),
                 static_cast<unsigned>(parsed),
                 static_cast<unsigned>(response_bytes));
    }
}

void WeatherService::run() {
    loadConfiguredLocation();
    publish(state_.configured ? app::TextId::None
                              : app::TextId::WeatherConfigure);
    Request request{};
    bool initial_automatic_wait = true;
    size_t automatic_failures = 0;
    while (true) {
        const DeviceSettingsSnapshot settings = settings_.snapshot();
        const bool automatic =
            (settings.automatic_theme || settings.automatic_brightness) &&
            settings.weather_configured;
        TickType_t wait = portMAX_DELAY;
        if (automatic) {
            if (initial_automatic_wait) {
                wait = kAutomaticInitialDelay;
            } else if (state_.updated_epoch == 0 ||
                       state_.load_state ==
                           app::ui_contract::WeatherLoadState::Error ||
                       state_.load_state ==
                           app::ui_contract::WeatherLoadState::Stale) {
                wait = kAutomaticRetryIntervals[std::min(
                    automatic_failures,
                    std::size(kAutomaticRetryIntervals) - 1)];
            } else {
                wait = kAutomaticRefreshInterval;
            }
        } else {
            automatic_failures = 0;
        }
        if (xQueueReceive(queue_, &request, wait) != pdTRUE) {
            if (automatic) {
                initial_automatic_wait = false;
                handleRefresh(false);
                if (state_.load_state ==
                        app::ui_contract::WeatherLoadState::Ready) {
                    automatic_failures = 0;
                } else if (automatic_failures + 1 <
                           std::size(kAutomaticRetryIntervals)) {
                    ++automatic_failures;
                }
                ESP_LOGI(kTag, "worker stack_hwm=%u",
                         static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)));
            }
            continue;
        }
        initial_automatic_wait = false;
        if (request.kind == RequestKind::SetUnits) {
            if (settings_.setWeatherUnits(request.units)) {
                state_.units = request.units;
                publish();
            } else {
                publish(app::TextId::SettingsSaveFailed);
            }
        } else if (request.kind == RequestKind::SetLocation) {
            handleLocation(request.query, request.country_code);
        } else {
            handleRefresh(request.force);
        }
        ESP_LOGI(kTag, "worker stack_hwm=%u",
                 static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)));
    }
}

} // namespace net
