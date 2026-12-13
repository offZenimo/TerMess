#include "bluetooth_conversation.hpp"

#include <sstream>
#include <vector>

int main() {
    using bluetooth::Conversation;
    using bluetooth::Result;
    std::vector<std::string> fromHost, fromGuest;
    auto hostSend = [&](const std::string& line) { fromHost.push_back(line); return true; };
    auto guestSend = [&](const std::string& line) { fromGuest.push_back(line); return true; };

    Conversation rejected("alice", true, hostSend);
    if (rejected.input("/reject") != Result::closed || !fromHost.empty()) return 1;
    Conversation premature("alice", true, hostSend);
    if (premature.receive("NAME bob\n") != Result::error || !fromHost.empty()) return 2;

    Conversation host("alice", true, hostSend);
    Conversation guest("bob", false, guestSend);
    if (guest.input("too early") != Result::running || !fromGuest.empty()) return 3;
    if (host.input("/accept") != Result::running || fromHost != std::vector<std::string>{"NAME alice"}) return 4;
    if (guest.receive("NAME al") != Result::running || !fromGuest.empty()) return 5;
    if (guest.receive("ice\n") != Result::running || fromGuest != std::vector<std::string>{"NAME bob"}) return 6;
    if (host.receive(fromGuest.front() + "\n") != Result::running) return 7;

    std::ostringstream transcript;
    auto* previous = std::cout.rdbuf(transcript.rdbuf());
    bool exchanged = guest.input("hello") == Result::running &&
        host.receive(fromGuest.back() + "\n") == Result::running &&
        host.input("reply") == Result::running &&
        guest.receive(fromHost.back() + "\n") == Result::running;
    std::cout.rdbuf(previous);
    if (!exchanged || transcript.str() != "bob: hello\nalice: reply\n") return 8;
    if (guest.input("/quit") != Result::closed) return 9;
    if (host.receive(std::string(bluetooth::messageLimit + 1, 'x')) != Result::error) return 10;

    fromHost.clear();
    fromGuest.clear();
    Conversation desktop("alice", true, hostSend, true);
    Conversation lite("bob", false, guestSend);
    if (desktop.input("/accept") != Result::running || lite.receive(fromHost.front() + "\n") != Result::running)
        return 11;
    transcript.str({});
    previous = std::cout.rdbuf(transcript.rdbuf());
    const auto text = std::string(u8"Проверка 👋");
    const bool interop = desktop.receive(fromGuest.front() + "\n") == Result::running &&
        desktop.input("/say /quit") == Result::running && fromHost.back() == "/quit" &&
        lite.receive(fromHost.back() + "\n") == Result::running &&
        lite.input(text) == Result::running && desktop.receive(fromGuest.back() + "\n") == Result::running;
    std::cout.rdbuf(previous);
    if (!interop || transcript.str() != "READY bob\nalice: /quit\nMESSAGE " + text + "\n") return 12;
    return 0;
}
