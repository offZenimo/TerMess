#pragma once

#include "storage.hpp"

#include <deque>
#include <set>
#include <string>
#include <string_view>
#include <vector>

struct Client {
    explicit Client(int socket) : fd(socket) {}

    int fd;
    std::string name;
    std::string input;
    std::string output;
    std::string presence = "online";
    std::set<std::string, std::less<>> rooms;
    bool authenticated = false;
    bool closeAfterWrite = false;
    bool disconnected = false;

    bool queue(std::string_view line);
    bool active() const { return !disconnected && !closeAfterWrite; }
};

class Chat {
public:
    Chat(std::vector<Client>& clients, Storage* storage) : clients(clients), storage(storage) {}
    void handle(Client& client, std::string_view line);
    void leave(const Client& client);

private:
    std::vector<Client>& clients;
    Storage* storage;
    std::deque<Message> recent;
    std::int64_t nextGuestId = -1;

    Client* findClient(std::string_view name);
    void registerClient(Client& client, std::string_view command, std::string_view args);
    void sendPrivate(Client& client, std::string_view command, std::string_view args);
    void changeMessage(Client& client, std::string_view command, std::string_view args);
    void setPresence(Client& client, std::string_view value);
    void search(Client& client, std::string_view prefix);
    void group(Client& client, std::string_view command, std::string_view args);
    void profile(Client& client, std::string_view command, std::string_view args);
    void history(Client& client, std::string_view peer);
    Message findMessage(const Client& client, std::int64_t id) const;
};
