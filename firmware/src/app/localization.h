#pragma once

#include <cstddef>
#include <cstdint>

#include "esp_err.h"

namespace app {

enum class BuiltinLanguage : uint8_t { Hungarian = 0, English, Count };
using LanguageIndex = uint8_t;

// Runtime language slots are deliberately stable and independent from the
// package's ISO code. Slot 0 is immutable English; slot 1 is the replaceable
// user language, whose factory fallback is Hungarian.
inline constexpr LanguageIndex kEnglishLanguage = 0;
inline constexpr LanguageIndex kUserLanguage = 1;
inline constexpr LanguageIndex kHungarianLanguage = kUserLanguage;
inline constexpr size_t kBuiltinLanguageCount = 2;
inline constexpr size_t kMaximumLanguages = 2;
inline constexpr size_t kLanguageCodeCapacity = 16;
inline constexpr size_t kLanguageNameCapacity = 40;
inline constexpr size_t kLanguageCountryCapacity = 3;
inline constexpr size_t kMaximumLanguagePackageBytes = 96 * 1024;
inline constexpr size_t kMaximumTranslationBytes = 384;

// The built-in catalog has grown beyond 255 entries. Keep semantic text IDs
// stable and leave room for future UI modules and downloadable languages.
enum class TextId : uint16_t {
#define FUSIONBEAT_TEXT(id, tag, hu, en) id,
#include "app/translations.def"
#undef FUSIONBEAT_TEXT
    Count,
    None = 0xffff,
};

struct LanguageInfo {
    char code[kLanguageCodeCapacity]{};
    char name[kLanguageNameCapacity]{};
    char country[kLanguageCountryCapacity]{};
    bool builtin = false;
};

enum class LanguagePackageResult : uint8_t {
    Ok,
    Invalid,
    TooLarge,
    CapacityReached,
    BuiltinConflict,
    StorageError,
    NotFound,
};

const char* textTag(TextId id);
const char* builtinText(BuiltinLanguage language, TextId id);

extern const char* const kTranslationLanguages[];
extern const char* const kTranslationTags[];
extern const char* const kTranslationStrings[];

class LocalizationRegistry final {
public:
    LocalizationRegistry();
    ~LocalizationRegistry();
    LocalizationRegistry(const LocalizationRegistry&) = delete;
    LocalizationRegistry& operator=(const LocalizationRegistry&) = delete;

    // Built-in languages are available even if LittleFS cannot be mounted.
    esp_err_t begin();
    size_t count() const { return count_; }
    const LanguageInfo* at(LanguageIndex index) const;
    bool find(const char* code, LanguageIndex& index) const;
    const char* text(LanguageIndex language, TextId id) const;

    // Custom packs are registered with LVGL by the UI task after lv_init().
    const char* const* lvglLanguages(LanguageIndex index) const;
    const char* const* lvglTranslations(LanguageIndex index) const;

    // Installation is validated and persisted atomically. A restart activates
    // a newly installed or replaced pack, keeping the live LVGL pack immutable.
    LanguagePackageResult installPackage(const char* json, size_t length,
                                         char* code_out, size_t code_out_size,
                                         char* error, size_t error_size) const;
    LanguagePackageResult removePackage(const char* code,
                                        char* error, size_t error_size) const;

private:
    struct Entry {
        LanguageInfo info{};
        const char* lvgl_languages[2]{};
        const char* translations[static_cast<size_t>(TextId::Count)]{};
        char* storage = nullptr;
    };

    void initializeBuiltins();
    bool loadDocument(const char* json, size_t length, Entry& entry,
                      char* error, size_t error_size) const;
    void clearEntry(Entry& entry) const;
    bool ensureLanguageDirectory() const;

    Entry entries_[kMaximumLanguages]{};
    size_t count_ = 0;
};

} // namespace app
