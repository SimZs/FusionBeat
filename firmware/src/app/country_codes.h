#pragma once

#include <cstddef>
#include <cstring>

namespace app {

// ISO-3166-1 alpha-2 codes accepted by Open-Meteo's countryCode filter.
// Codes are language-neutral on the device; the WebUI resolves their display
// names with Intl.DisplayNames in the browser's locale.
inline constexpr char kWeatherCountryCodes[][3] = {
    "AD", "AE", "AF", "AG", "AI", "AL", "AM", "AO", "AQ", "AR", "AS",
    "AT", "AU", "AW", "AX", "AZ", "BA", "BB", "BD", "BE", "BF", "BG",
    "BH", "BI", "BJ", "BL", "BM", "BN", "BO", "BQ", "BR", "BS", "BT",
    "BV", "BW", "BY", "BZ", "CA", "CC", "CD", "CF", "CG", "CH", "CI",
    "CK", "CL", "CM", "CN", "CO", "CR", "CU", "CV", "CW", "CX", "CY",
    "CZ", "DE", "DJ", "DK", "DM", "DO", "DZ", "EC", "EE", "EG", "EH",
    "ER", "ES", "ET", "FI", "FJ", "FK", "FM", "FO", "FR", "GA", "GB",
    "GD", "GE", "GF", "GG", "GH", "GI", "GL", "GM", "GN", "GP", "GQ",
    "GR", "GS", "GT", "GU", "GW", "GY", "HK", "HM", "HN", "HR", "HT",
    "HU", "ID", "IE", "IL", "IM", "IN", "IO", "IQ", "IR", "IS", "IT",
    "JE", "JM", "JO", "JP", "KE", "KG", "KH", "KI", "KM", "KN", "KP",
    "KR", "KW", "KY", "KZ", "LA", "LB", "LC", "LI", "LK", "LR", "LS",
    "LT", "LU", "LV", "LY", "MA", "MC", "MD", "ME", "MF", "MG", "MH",
    "MK", "ML", "MM", "MN", "MO", "MP", "MQ", "MR", "MS", "MT", "MU",
    "MV", "MW", "MX", "MY", "MZ", "NA", "NC", "NE", "NF", "NG", "NI",
    "NL", "NO", "NP", "NR", "NU", "NZ", "OM", "PA", "PE", "PF", "PG",
    "PH", "PK", "PL", "PM", "PN", "PR", "PS", "PT", "PW", "PY", "QA",
    "RE", "RO", "RS", "RU", "RW", "SA", "SB", "SC", "SD", "SE", "SG",
    "SH", "SI", "SJ", "SK", "SL", "SM", "SN", "SO", "SR", "SS", "ST",
    "SV", "SX", "SY", "SZ", "TC", "TD", "TF", "TG", "TH", "TJ", "TK",
    "TL", "TM", "TN", "TO", "TR", "TT", "TV", "TW", "TZ", "UA", "UG",
    "UM", "US", "UY", "UZ", "VA", "VC", "VE", "VG", "VI", "VN", "VU",
    "WF", "WS", "YE", "YT", "ZA", "ZM", "ZW",
};

inline constexpr size_t kWeatherCountryCodeCount =
    sizeof(kWeatherCountryCodes) / sizeof(kWeatherCountryCodes[0]);

inline bool validWeatherCountryCode(const char* code) {
    if (!code || !code[0]) return true; // Empty means automatic country matching.
    if (!code[1] || code[2]) return false;
    for (const auto& candidate : kWeatherCountryCodes) {
        if (candidate[0] == code[0] && candidate[1] == code[1]) return true;
    }
    return false;
}

// Dropdown selection zero is "Automatic"; ISO entries start at one.
inline size_t weatherCountrySelection(const char* code) {
    if (!code || !code[0]) return 0;
    for (size_t index = 0; index < kWeatherCountryCodeCount; ++index) {
        if (std::strcmp(kWeatherCountryCodes[index], code) == 0) return index + 1;
    }
    return 0;
}

inline bool weatherCountryCodeAt(size_t selection, char output[3]) {
    if (!output) return false;
    output[0] = output[1] = output[2] = '\0';
    if (selection == 0) return true;
    const size_t index = selection - 1;
    if (index >= kWeatherCountryCodeCount) return false;
    output[0] = kWeatherCountryCodes[index][0];
    output[1] = kWeatherCountryCodes[index][1];
    return true;
}

} // namespace app
