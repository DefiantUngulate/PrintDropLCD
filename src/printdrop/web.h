#pragma once
constexpr uint64_t MAX_UPLOAD_SIZE = 4294967295ULL; // Or your custom limit (e.g., 500ULL * 1024 * 1024)


// HTTP server: static UI from LittleFS plus the JSON file API.

namespace web {
bool begin();
void loop();
bool rebootRequested();
}  // namespace web
