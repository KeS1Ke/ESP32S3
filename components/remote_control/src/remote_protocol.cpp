#include "remote_protocol.h"
#include <string_view>
#include <string.h>

static constexpr char ascii_lower(char c)
{
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

static bool iequal(std::string_view a, std::string_view b)
{
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (ascii_lower(a[i]) != ascii_lower(b[i])) return false;
    return true;
}

const char *remote_upload_directory(const char *name)
{
    if (!name) return nullptr;
    const std::string_view basename(name, strnlen(name, 97));
    if (basename.empty() || basename.size() > 96 || basename.front() == '.' ||
        basename.back() == '.' || basename.back() == ' ') return nullptr;
    if (basename.find_first_of("/\\:*?\"<>|") != std::string_view::npos) return nullptr;
    for (unsigned char byte : basename)
        if (byte < 32 || byte == 127) return nullptr;
    const auto dot = basename.rfind('.');
    if (dot == std::string_view::npos) return nullptr;
    const auto ext = basename.substr(dot);
    static constexpr struct { std::string_view ext; const char *dir; } kDirs[] = {
        {".mp3", "/sdcard/MUSIC"}, {".wav", "/sdcard/MUSIC"}, {".flac", "/sdcard/MUSIC"},
        {".jpg", "/sdcard/PICTURE"}, {".jpeg", "/sdcard/PICTURE"}, {".png", "/sdcard/PICTURE"},
        {".bmp", "/sdcard/PICTURE"}, {".avi", "/sdcard/VIDEO"},
    };
    for (const auto &entry : kDirs)
        if (iequal(ext, entry.ext)) return entry.dir;
    return nullptr;
}

bool remote_equal(const char *left, const char *right, size_t length)
{
    unsigned difference = 0;
    for (size_t i = 0; i < length; ++i) difference |= (unsigned char)left[i] ^ (unsigned char)right[i];
    return difference == 0;
}

remote_command_t remote_parse(const char *body, size_t length, int *value)
{
    static constexpr struct { std::string_view text; remote_command_t command; } allowed[] = {
        {"play", REMOTE_PLAY}, {"pause", REMOTE_PAUSE}, {"next", REMOTE_NEXT},
        {"previous", REMOTE_PREVIOUS}, {"voice_on", REMOTE_VOICE_ON},
        {"voice_off", REMOTE_VOICE_OFF}, {"capture", REMOTE_CAPTURE}
    };
    if (!body) return REMOTE_INVALID;
    const std::string_view command(body, length);
    for (auto &entry : allowed)
        if (command == entry.text) return entry.command;
    constexpr std::string_view prefix("volume=");
    if (!command.starts_with(prefix)) return REMOTE_INVALID;
    const auto digits = command.substr(prefix.size());
    if (digits.empty() || digits.size() > 3) return REMOTE_INVALID;
    int volume = 0;
    for (char digit : digits) {
        if (digit < '0' || digit > '9') return REMOTE_INVALID;
        volume = volume * 10 + digit - '0';
    }
    if (volume > 100) return REMOTE_INVALID;
    if (value) *value = volume;
    return REMOTE_VOLUME;
}
