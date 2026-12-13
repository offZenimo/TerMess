#pragma once

#include "integer.hpp"
#include <cstddef>
#include <string>
#include <string_view>

namespace protocol {

inline constexpr int defaultPort = 5555;
inline constexpr std::size_t maxLineLength = 1024;
inline constexpr std::size_t maxAvatarBase64Bytes = 24576;
inline constexpr std::size_t avatarChunkBytes = 768;
inline constexpr std::size_t maxNameLength = 24;
inline constexpr std::size_t maxResponseLength = maxLineLength + 128;
inline constexpr std::size_t maxFileBytes = 5 * 1024 * 1024;
inline constexpr std::size_t maxExtendedFileBytes = 10 * 1024 * 1024;
inline constexpr std::size_t maxFileNameBytes = 180;
inline constexpr std::size_t maxFileCaptionBytes = 256;
inline constexpr std::size_t maxFileChunkBytes = 720;
inline constexpr unsigned maxIncomingFiles = 2;
inline constexpr int historyPageSize = 20;
inline constexpr int pinnedHistorySize = 20;
inline constexpr std::size_t maxBlockedUsers = 256;

inline constexpr std::string_view anonymousForward = "~";

struct Reaction {
    std::string_view code;
    std::string_view emoji;
};

inline constexpr Reaction reactions[] = {
    {"like", u8"\U0001F44D"}, {"heart", u8"\u2764\uFE0F"}, {"laugh", u8"\U0001F604"}, {"fire", u8"\U0001F525"},
    {"celebrate", u8"\U0001F389"}, {"clap", u8"\U0001F44F"}, {"think", u8"\U0001F914"}, {"eyes", u8"\U0001F440"},
    {"surprise", u8"\U0001F62E"}, {"sad", u8"\U0001F622"}, {"angry", u8"\U0001F620"}, {"dislike", u8"\U0001F44E"},
    {"check", u8"\u2705"}, {"hug", u8"\U0001F917"}, {"star", u8"\u2B50"}, {"rocket", u8"\U0001F680"},
    {"party", u8"\U0001F973"}, {"smile", u8"\U0001F60A"}, {"pray", u8"\U0001F64F"}, {"sparkle", u8"\u2728"},
    {"handshake", u8"\U0001F91D"}, {"coffee", u8"\u2615"}, {"idea", u8"\U0001F4A1"}, {"strong", u8"\U0001F4AA"},
};

inline std::string_view reactionEmoji(std::string_view code) {
    for (const auto& reaction : reactions) {
        if (reaction.code == code) {
            return reaction.emoji;
        }
    }
    return {};
}

inline int parsePort(std::string_view text) {
    int port = 0;
    options::parseInteger(text, port, 1, 65535);
    return port;
}

inline bool isValidName(std::string_view name) {
    if (name.empty() || name.size() > maxNameLength) {
        return false;
    }
    for (char character : name) {
        if (!((character >= 'a' && character <= 'z') ||
              (character >= 'A' && character <= 'Z') ||
              (character >= '0' && character <= '9') || character == '_')) {
            return false;
        }
    }
    return true;
}

inline bool isValidDeviceKey(std::string_view key) {
    return key.size() == 64 && key.find_first_not_of("0123456789abcdef") == std::string_view::npos;
}

inline void trimCarriageReturn(std::string& line) {
    if (!line.empty() && line.back() == '\r') {
        line.pop_back();
    }
}

}  // namespace protocol
