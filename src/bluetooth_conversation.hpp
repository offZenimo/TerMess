#pragma once

#include "protocol.hpp"
#include <iostream>
#include <utility>

namespace bluetooth {
inline constexpr int channel = 17;
inline constexpr std::size_t messageLimit = 512;

enum class Result { running, closed, error };

// Both RFCOMM transports use newline-delimited UTF-8 and the same approval handshake.
template<class Send>
class Conversation {
public:
    Conversation(std::string name, bool host, Send send, bool control = false)
        : name(std::move(name)), host(host), approved(!host), send(send), control(control) {
        std::cout << (host ? "Type /accept or /reject." : "Waiting for approval. Type /quit to cancel.") << std::endl;
    }

    Result receive(std::string_view bytes) {
        if (!approved) return Result::error;
        for (unsigned char c : bytes) {
            if (c != '\n') {
                if (line.size() == messageLimit || c < 32 || c == 127) return Result::error;
                line.push_back(static_cast<char>(c));
                continue;
            }
            if (peer.empty()) {
                if (line.compare(0, 5, "NAME ") != 0 || !protocol::isValidName(line.substr(5)))
                    return Result::error;
                peer = line.substr(5);
                if (!host && !send("NAME " + name)) return Result::error;
                if (control)
                    std::cout << "READY " << peer << std::endl;
                else
                    std::cout << "Chat with " << peer << ". Type text or /quit." << std::endl;
            } else {
                if (control)
                    std::cout << "MESSAGE " << line << std::endl;
                else
                    std::cout << peer << ": " << line << std::endl;
            }
            line.clear();
        }
        return Result::running;
    }

    Result input(const std::string& text) {
        if (control && text.compare(0, 5, "/say ") == 0) {
            const auto body = text.substr(5);
            return !peer.empty() && !body.empty() && body.size() <= messageLimit && send(body)
                ? Result::running : Result::error;
        }
        if (text == "/quit" || (!approved && text == "/reject")) return Result::closed;
        if (!approved && text == "/accept") {
            approved = true;
            if (!send("NAME " + name)) return Result::error;
        } else if (peer.empty()) {
            std::cerr << "Connection pending.\n";
        } else if (!text.empty() && !send(text)) {
            return Result::error;
        }
        return Result::running;
    }
private:
    std::string name;
    bool host;
    bool approved;
    Send send;
    bool control;
    std::string peer;
    std::string line;
};
}
