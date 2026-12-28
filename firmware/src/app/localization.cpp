#include "app/localization.h"

#include <array>
#include <cerrno>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/stat.h>

#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "net/edge_storage.h"

namespace app {

const char* const kTranslationLanguages[] = {"hu", "en", nullptr};

const char* const kTranslationTags[] = {
#define FUSIONBEAT_TEXT(id, tag, hu, en) tag,
#include "app/translations.def"
#undef FUSIONBEAT_TEXT
    nullptr,
};

const char* const kTranslationStrings[] = {
#define FUSIONBEAT_TEXT(id, tag, hu, en) hu, en,
#include "app/translations.def"
#undef FUSIONBEAT_TEXT
};

namespace {
constexpr char kTag[] = "fusionbeat_language";
constexpr char kDataDirectory[] = "/edgefs/data";
constexpr char kLanguageDirectory[] = "/edgefs/data/fusionbeat_languages";
constexpr char kUserLanguagePath[] = "/edgefs/data/fusionbeat_languages/user.json";
constexpr char kUserLanguageTemporaryPath[] =
    "/edgefs/data/fusionbeat_languages/user.json.tmp";
constexpr size_t kTextCount = static_cast<size_t>(TextId::Count);
constexpr size_t kBuiltinCount = static_cast<size_t>(BuiltinLanguage::Count);
static_assert(kBuiltinCount == kBuiltinLanguageCount);
static_assert(sizeof(kTranslationStrings) / sizeof(kTranslationStrings[0]) ==
              kTextCount * kBuiltinLanguageCount);
static_assert(sizeof(kTranslationTags) / sizeof(kTranslationTags[0]) == kTextCount + 1);

struct LanguageDocumentWorkspace {
    std::array<const char*, kTextCount> custom{};
    std::array<bool, kTextCount> seen{};
};

void* cjsonPsramAllocate(size_t bytes) {
    void* memory = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!memory) {
        memory = heap_caps_malloc(bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    }
    return memory;
}

void cjsonHeapFree(void* memory) {
    heap_caps_free(memory);
}

void configureCjsonAllocator() {
    // cJSON otherwise creates every small DOM node in scarce internal RAM.
    // Language packs contain hundreds of flat entries, while weather, album
    // and WebUI JSON parsing can run concurrently with audio. A single stable
    // process-wide hook keeps those transient trees in PSRAM and uses the same
    // ESP heap free function for both the primary and fallback allocations.
    cJSON_Hooks hooks{};
    hooks.malloc_fn = cjsonPsramAllocate;
    hooks.free_fn = cjsonHeapFree;
    cJSON_InitHooks(&hooks);
}

void setError(char* error, size_t size, const char* message) {
    if (error && size) std::snprintf(error, size, "%s", message ? message : "");
}

bool normalizeLanguageCode(const char* input, char* output, size_t output_size) {
    if (!input || !output || output_size < 3) return false;
    const size_t length = std::strlen(input);
    if (length < 2 || length >= output_size || input[0] == '-' || input[length - 1] == '-') {
        return false;
    }
    bool previous_dash = false;
    for (size_t i = 0; i < length; ++i) {
        const unsigned char value = static_cast<unsigned char>(input[i]);
        if (value == '-') {
            if (previous_dash) return false;
            output[i] = '-';
            previous_dash = true;
        } else if (std::isalnum(value)) {
            output[i] = static_cast<char>(std::tolower(value));
            previous_dash = false;
        } else {
            return false;
        }
    }
    output[length] = '\0';
    if (std::strcmp(output, "cs") == 0) output[1] = 'z';
    return true;
}

bool validUtf8Text(const char* value, size_t maximum) {
    if (!value) return false;
    const auto* bytes = reinterpret_cast<const unsigned char*>(value);
    const size_t length = std::strlen(value);
    if (!length || length >= maximum) return false;
    for (size_t i = 0; i < length;) {
        const unsigned char first = bytes[i];
        // A few translated labels deliberately contain an LVGL line break
        // (Bluetooth details and the firmware warning). Reject every other
        // control character, but keep the catalog's safe multiline layout.
        if ((first < 0x20 && first != '\n') || first == 0x7f) return false;
        if (first < 0x80) {
            ++i;
            continue;
        }
        size_t continuation = 0;
        uint32_t codepoint = 0;
        if ((first & 0xe0) == 0xc0) {
            continuation = 1;
            codepoint = first & 0x1f;
        } else if ((first & 0xf0) == 0xe0) {
            continuation = 2;
            codepoint = first & 0x0f;
        } else if ((first & 0xf8) == 0xf0) {
            continuation = 3;
            codepoint = first & 0x07;
        } else {
            return false;
        }
        if (i + continuation >= length) return false;
        for (size_t j = 1; j <= continuation; ++j) {
            if ((bytes[i + j] & 0xc0) != 0x80) return false;
            codepoint = (codepoint << 6) | (bytes[i + j] & 0x3f);
        }
        if ((continuation == 1 && codepoint < 0x80) ||
            (continuation == 2 && codepoint < 0x800) ||
            (continuation == 3 && codepoint < 0x10000) ||
            codepoint > 0x10ffff || (codepoint >= 0xd800 && codepoint <= 0xdfff)) {
            return false;
        }
        i += continuation + 1;
    }
    return true;
}

bool formatSignature(const char* text, char* signature, size_t capacity) {
    size_t used = 0;
    for (size_t i = 0; text && text[i]; ++i) {
        if (text[i] != '%') continue;
        char next = text[++i];
        if (!next) return false;
        if (next == '%') continue;

        // Keep translated printf arguments type-compatible with the built-in
        // English catalog.  The UI currently uses %s, %u and %.1f; accepting
        // an optional positional index/precision also keeps future language
        // packs safe without tying the validator to one exact presentation.
        while (std::isdigit(static_cast<unsigned char>(next))) {
            next = text[++i];
        }
        if (next == '$') next = text[++i];
        if (next == '.') {
            next = text[++i];
            if (!std::isdigit(static_cast<unsigned char>(next))) return false;
            while (std::isdigit(static_cast<unsigned char>(next))) {
                next = text[++i];
            }
        }
        if (next != 's' && next != 'u' && next != 'd' && next != 'f') {
            return false;
        }
        if (used + 1 >= capacity) return false;
        signature[used++] = next;
    }
    if (capacity) signature[used] = '\0';
    return true;
}

int textIndex(const char* tag) {
    if (!tag) return -1;
    for (size_t i = 0; i < kTextCount; ++i) {
        if (std::strcmp(tag, kTranslationTags[i]) == 0) return static_cast<int>(i);
    }
    return -1;
}

char* allocateTranslationStorage(size_t bytes) {
    if (!bytes) return nullptr;
    void* memory = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!memory) memory = std::malloc(bytes);
    return static_cast<char*>(memory);
}
} // namespace

const char* textTag(TextId id) {
    const size_t index = static_cast<size_t>(id);
    return index < kTextCount ? kTranslationTags[index] : "";
}

const char* builtinText(BuiltinLanguage language, TextId id) {
    const size_t text_index = static_cast<size_t>(id);
    size_t language_index = static_cast<size_t>(language);
    if (text_index >= kTextCount) return "";
    if (language_index >= kBuiltinLanguageCount) language_index = 0;
    return kTranslationStrings[text_index * kBuiltinLanguageCount + language_index];
}

LocalizationRegistry::LocalizationRegistry() {
    configureCjsonAllocator();
    initializeBuiltins();
}

LocalizationRegistry::~LocalizationRegistry() {
    clearEntry(entries_[kUserLanguage]);
}

void LocalizationRegistry::initializeBuiltins() {
    count_ = kBuiltinLanguageCount;
    std::snprintf(entries_[kEnglishLanguage].info.code, kLanguageCodeCapacity, "en");
    std::snprintf(entries_[kEnglishLanguage].info.name, kLanguageNameCapacity, "English");
    std::snprintf(entries_[kEnglishLanguage].info.country,
                  kLanguageCountryCapacity, "GB");
    entries_[kEnglishLanguage].info.builtin = true;
    std::snprintf(entries_[kUserLanguage].info.code, kLanguageCodeCapacity, "hu");
    std::snprintf(entries_[kUserLanguage].info.name, kLanguageNameCapacity, "Magyar");
    std::snprintf(entries_[kUserLanguage].info.country,
                  kLanguageCountryCapacity, "HU");
    entries_[kUserLanguage].info.builtin = false;
}

void LocalizationRegistry::clearEntry(Entry& entry) const {
    if (entry.storage) std::free(entry.storage);
    entry = Entry{};
}

bool LocalizationRegistry::ensureLanguageDirectory() const {
    if (mkdir(kDataDirectory, 0755) != 0 && errno != EEXIST) {
        ESP_LOGE(kTag, "could not create data directory: errno=%d", errno);
        return false;
    }
    if (mkdir(kLanguageDirectory, 0755) == 0 || errno == EEXIST) return true;
    ESP_LOGE(kTag, "could not create language directory: errno=%d", errno);
    return false;
}

esp_err_t LocalizationRegistry::begin() {
    clearEntry(entries_[kUserLanguage]);
    initializeBuiltins();
    const esp_err_t mounted = net::mountEdgeStorage();
    if (mounted != ESP_OK) return mounted;
    if (!ensureLanguageDirectory()) return ESP_FAIL;
    FILE* file = std::fopen(kUserLanguagePath, "rb");
    if (file) {
        bool loaded = false;
        if (std::fseek(file, 0, SEEK_END) == 0) {
            const long file_size = std::ftell(file);
            if (file_size > 0 &&
                file_size <= static_cast<long>(kMaximumLanguagePackageBytes) &&
                std::fseek(file, 0, SEEK_SET) == 0) {
                char* document = static_cast<char*>(
                    std::malloc(static_cast<size_t>(file_size) + 1));
                if (!document) {
                    std::fclose(file);
                    return ESP_ERR_NO_MEM;
                }
                const size_t read = std::fread(
                    document, 1, static_cast<size_t>(file_size), file);
                document[read] = '\0';
                char error[128]{};
                loaded = read == static_cast<size_t>(file_size) &&
                         loadDocument(document, read, entries_[kUserLanguage],
                                      error, sizeof(error));
                if (!loaded) {
                    ESP_LOGW(kTag, "ignored user language package: %s",
                             error[0] ? error : "invalid document");
                    clearEntry(entries_[kUserLanguage]);
                    initializeBuiltins();
                }
                std::free(document);
            }
        }
        std::fclose(file);
        if (loaded) {
            ESP_LOGI(kTag, "loaded user language %s (%s)",
                     entries_[kUserLanguage].info.code,
                     entries_[kUserLanguage].info.name);
        }
    }
    ESP_LOGI(kTag, "language slots ready: English + %s",
             entries_[kUserLanguage].info.name);
    return ESP_OK;
}

const LanguageInfo* LocalizationRegistry::at(LanguageIndex index) const {
    return index < count_ ? &entries_[index].info : nullptr;
}

bool LocalizationRegistry::find(const char* code, LanguageIndex& index) const {
    char normalized[kLanguageCodeCapacity]{};
    if (!normalizeLanguageCode(code, normalized, sizeof(normalized))) return false;
    for (size_t i = 0; i < count_; ++i) {
        if (std::strcmp(entries_[i].info.code, normalized) == 0) {
            index = static_cast<LanguageIndex>(i);
            return true;
        }
    }
    return false;
}

const char* LocalizationRegistry::text(LanguageIndex language, TextId id) const {
    const size_t text_index = static_cast<size_t>(id);
    if (text_index >= kTextCount) return "";
    if (language == kEnglishLanguage)
        return builtinText(BuiltinLanguage::English, id);
    if (language != kUserLanguage) language = kUserLanguage;
    const char* translated = entries_[kUserLanguage].translations[text_index];
    return translated ? translated : builtinText(BuiltinLanguage::Hungarian, id);
}

const char* const* LocalizationRegistry::lvglLanguages(LanguageIndex index) const {
    return index == kUserLanguage && entries_[index].storage
        ? entries_[index].lvgl_languages : nullptr;
}

const char* const* LocalizationRegistry::lvglTranslations(LanguageIndex index) const {
    return index == kUserLanguage && entries_[index].storage
        ? entries_[index].translations : nullptr;
}

bool LocalizationRegistry::loadDocument(const char* json, size_t length, Entry& entry,
                                        char* error, size_t error_size) const {
    clearEntry(entry);
    if (!json || !length || length > kMaximumLanguagePackageBytes ||
        std::memchr(json, '\0', length)) {
        setError(error, error_size, "empty or oversized package");
        return false;
    }
    cJSON* root = cJSON_ParseWithLength(json, length);
    if (!root || !cJSON_IsObject(root)) {
        setError(error, error_size, "invalid JSON object");
        cJSON_Delete(root);
        return false;
    }
    const cJSON* schema = cJSON_GetObjectItemCaseSensitive(root, "schema");
    const cJSON* code = cJSON_GetObjectItemCaseSensitive(root, "code");
    const cJSON* name = cJSON_GetObjectItemCaseSensitive(root, "name");
    const cJSON* country = cJSON_GetObjectItemCaseSensitive(root, "country");
    const cJSON* translations = cJSON_GetObjectItemCaseSensitive(root, "translations");
    if (!cJSON_IsNumber(schema) || schema->valuedouble != 1 ||
        !cJSON_IsString(code) || !cJSON_IsString(name) || !cJSON_IsObject(translations) ||
        !normalizeLanguageCode(code->valuestring, entry.info.code,
                               sizeof(entry.info.code)) ||
        !validUtf8Text(name->valuestring, sizeof(entry.info.name))) {
        setError(error, error_size, "schema, code, name or translations is invalid");
        cJSON_Delete(root);
        clearEntry(entry);
        return false;
    }
    std::snprintf(entry.info.name, sizeof(entry.info.name), "%s", name->valuestring);
    const char* country_text = cJSON_IsString(country) ? country->valuestring : nullptr;
    if (country_text && std::strlen(country_text) == 2 &&
        std::isalpha(static_cast<unsigned char>(country_text[0])) &&
        std::isalpha(static_cast<unsigned char>(country_text[1]))) {
        entry.info.country[0] = static_cast<char>(std::toupper(country_text[0]));
        entry.info.country[1] = static_cast<char>(std::toupper(country_text[1]));
        entry.info.country[2] = '\0';
    } else {
        entry.info.country[0] = static_cast<char>(std::toupper(entry.info.code[0]));
        entry.info.country[1] = static_cast<char>(std::toupper(entry.info.code[1]));
        entry.info.country[2] = '\0';
    }
    entry.info.builtin = false;
    if (std::strcmp(entry.info.code, "en") == 0) {
        setError(error, error_size, "the immutable English slot cannot be replaced");
        cJSON_Delete(root);
        clearEntry(entry);
        return false;
    }

    auto* workspace = static_cast<LanguageDocumentWorkspace*>(
        heap_caps_calloc(1, sizeof(LanguageDocumentWorkspace),
                         MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!workspace) {
        workspace = static_cast<LanguageDocumentWorkspace*>(
            heap_caps_calloc(1, sizeof(LanguageDocumentWorkspace),
                             MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    }
    if (!workspace) {
        setError(error, error_size, "not enough memory to validate language package");
        cJSON_Delete(root);
        clearEntry(entry);
        return false;
    }
    size_t storage_size = 0;
    size_t known_count = 0;
    for (const cJSON* item = translations->child; item; item = item->next) {
        const int index = textIndex(item->string);
        if (index < 0) continue; // Forward-compatible: later firmware may know this tag.
        if (workspace->seen[index] || !cJSON_IsString(item) ||
            !validUtf8Text(item->valuestring, kMaximumTranslationBytes)) {
            setError(error, error_size, "duplicate or invalid translation value");
            heap_caps_free(workspace);
            cJSON_Delete(root);
            clearEntry(entry);
            return false;
        }
        char expected[16]{};
        char actual[16]{};
        const TextId id = static_cast<TextId>(index);
        if (!formatSignature(builtinText(BuiltinLanguage::English, id), expected,
                             sizeof(expected)) ||
            !formatSignature(item->valuestring, actual, sizeof(actual)) ||
            std::strcmp(expected, actual) != 0) {
            setError(error, error_size, "translation format parameters do not match");
            heap_caps_free(workspace);
            cJSON_Delete(root);
            clearEntry(entry);
            return false;
        }
        workspace->seen[index] = true;
        workspace->custom[index] = item->valuestring;
        storage_size += std::strlen(item->valuestring) + 1;
        ++known_count;
    }
    if (!known_count) {
        setError(error, error_size, "package has no known translation keys");
        heap_caps_free(workspace);
        cJSON_Delete(root);
        clearEntry(entry);
        return false;
    }
    entry.storage = allocateTranslationStorage(storage_size);
    if (!entry.storage) {
        setError(error, error_size, "not enough memory for language package");
        heap_caps_free(workspace);
        cJSON_Delete(root);
        clearEntry(entry);
        return false;
    }
    // Older Hungarian packs can use the built-in Hungarian labels for new controls.
    const auto fallback = std::strcmp(entry.info.code, "hu") == 0
        ? BuiltinLanguage::Hungarian : BuiltinLanguage::English;
    char* cursor = entry.storage;
    for (size_t i = 0; i < kTextCount; ++i) {
        if (workspace->custom[i]) {
            const size_t bytes = std::strlen(workspace->custom[i]) + 1;
            std::memcpy(cursor, workspace->custom[i], bytes);
            entry.translations[i] = cursor;
            cursor += bytes;
        } else {
            entry.translations[i] = builtinText(fallback,
                                                 static_cast<TextId>(i));
        }
    }
    entry.lvgl_languages[0] = entry.info.code;
    entry.lvgl_languages[1] = nullptr;
    heap_caps_free(workspace);
    cJSON_Delete(root);
    setError(error, error_size, "");
    return true;
}

LanguagePackageResult LocalizationRegistry::installPackage(
    const char* json, size_t length, char* code_out, size_t code_out_size,
    char* error, size_t error_size) const {
    if (length > kMaximumLanguagePackageBytes) {
        setError(error, error_size, "language package is larger than 96 KiB");
        return LanguagePackageResult::TooLarge;
    }
    auto* candidate = static_cast<Entry*>(
        heap_caps_calloc(1, sizeof(Entry), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!candidate) {
        candidate = static_cast<Entry*>(
            heap_caps_calloc(1, sizeof(Entry), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    }
    if (!candidate) {
        setError(error, error_size, "not enough memory to validate language package");
        return LanguagePackageResult::StorageError;
    }
    if (!loadDocument(json, length, *candidate, error, error_size)) {
        heap_caps_free(candidate);
        return LanguagePackageResult::Invalid;
    }
    if (net::mountEdgeStorage() != ESP_OK || !ensureLanguageDirectory()) {
        clearEntry(*candidate);
        heap_caps_free(candidate);
        setError(error, error_size, "LittleFS is unavailable");
        return LanguagePackageResult::StorageError;
    }
    FILE* file = std::fopen(kUserLanguageTemporaryPath, "wb");
    bool okay = file && std::fwrite(json, 1, length, file) == length;
    if (file && okay && std::fflush(file) != 0) okay = false;
    if (file && std::fclose(file) != 0) okay = false;
    if (!file || !okay ||
        std::rename(kUserLanguageTemporaryPath, kUserLanguagePath) != 0) {
        std::remove(kUserLanguageTemporaryPath);
        clearEntry(*candidate);
        heap_caps_free(candidate);
        setError(error, error_size, "could not save package atomically");
        return LanguagePackageResult::StorageError;
    }
    if (code_out && code_out_size) {
        std::snprintf(code_out, code_out_size, "%s", candidate->info.code);
    }
    ESP_LOGI(kTag, "user language slot replaced with %s; restart required",
             candidate->info.code);
    clearEntry(*candidate);
    heap_caps_free(candidate);
    setError(error, error_size, "");
    return LanguagePackageResult::Ok;
}

LanguagePackageResult LocalizationRegistry::removePackage(
    const char* code, char* error, size_t error_size) const {
    (void)code;
    setError(error, error_size,
             "the two fixed language slots cannot be deleted");
    return LanguagePackageResult::BuiltinConflict;
}

} // namespace app
