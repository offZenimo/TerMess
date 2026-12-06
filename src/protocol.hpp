#pragma once

#include "integer.hpp"
#include <cstddef>
#include <string>
#include <string_view>

namespace protocol {

inline constexpr int defaultPort = 5555;
inline constexpr std::size_t maxLineLength = 1024;
inline constexpr std::size_t maxNameLength = 24;
inline constexpr std::size_t maxResponseLength = maxLineLength + 128;
inline constexpr std::size_t maxFileBytes = 5 * 1024 * 1024;
inline constexpr std::size_t maxFileNameBytes = 180;
inline constexpr std::size_t maxFileChunkBytes = 720;
inline constexpr unsigned maxIncomingFiles = 2;
inline constexpr int historyPageSize = 20;
inline constexpr int pinnedHistorySize = 20;

inline constexpr std::string_view anonymousForward = "~";

struct Reaction {
    std::string_view code;
    std::string_view emoji;
};

inline constexpr Reaction reactions[] = {
    {"like", u8"👍"}, {"heart", u8"❤️"}, {"laugh", u8"😄"}, {"fire", u8"🔥"},
    {"celebrate", u8"🎉"}, {"clap", u8"👏"}, {"think", u8"🤔"}, {"eyes", u8"👀"},
    {"surprise", u8"😮"}, {"sad", u8"😢"}, {"angry", u8"😠"}, {"dislike", u8"👎"},
    {"check", u8"✅"}, {"hug", u8"🤗"}, {"star", u8"⭐"}, {"rocket", u8"🚀"},
    {"party", u8"🥳"}, {"smile", u8"😊"}, {"pray", u8"🙏"}, {"sparkle", u8"✨"},
    {"handshake", u8"🤝"}, {"coffee", u8"☕"}, {"idea", u8"💡"}, {"strong", u8"💪"},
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
