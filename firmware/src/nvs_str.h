#pragma once
#include <Preferences.h>

// getString() on a missing key logs a NOT_FOUND error line every call; the
// printer task asks every half second while Wi-Fi is down. Check first.
static inline String nvs_str(Preferences& p, const char* key, const char* def = "") {
    return p.isKey(key) ? p.getString(key, def) : String(def);
}
