#pragma once

#include "storage.hpp"
#include "tls.hpp"

#include <chrono>
#include <deque>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

struct FileUpload {
    std::uint64_t id;
    std::size_t remaining;
    std::string room;
    std::vector<int> recipients;
    std::chrono::steady_clock::time_point deadline;
    std::string target{};
};

struct Client {
    explicit Client(int socket) : fd(socket) {}

    int fd;
    tls::Session ssl;
    bool handshaking = false;
    short handshakeEvent = 0;
    short readEvent = 0;
    short writeEvent = 0;
    std::size_t retryWriteSize = 0;
    std::chrono::steady_clock::time_point handshakeDeadline;
    std::string name;
    std::string input;
    std::string output;
    std::string presence = "online";
    std::set<std::string, std::less<>> rooms;
    std::set<std::string, std::less<>> blockedUsers;
    bool authenticated = false;
    bool closeAfterWrite = false;
    bool disconnected = false;
    bool fileSupport = false;
    bool extendedFiles = false;
    bool chatActions = false;
    bool chatActions2 = false;
    bool chatActions3 = false;
    unsigned incomingFiles = 0;
    std::optional<FileUpload> upload;

    bool queue(std::string_view line);
    bool canQueue(std::string_view line) const;
    bool active() const { return !disconnected && !closeAfterWrite; }
};

class Chat {
public:
    Chat(std::vector<Client>& clients, Storage* storage) : clients(clients), storage(storage) {}
    void handle(Client& client, std::string_view line);
    void leave(Client& client);
    bool hasFileUploads() const;
    void expireFileUploads();

private:
    std::vector<Client>& clients;
    Storage* storage;
    std::deque<Message> recent;
    std::int64_t nextGuestId = -1;
    std::uint64_t nextFileId = 1;

    Client* findClient(std::string_view name);
    void registerClient(Client& client, std::string_view command, std::string_view args);
    void sendPrivate(Client& client, std::string_view command, std::string_view args,
                     std::string_view forwardedFrom = {});
    void forwardMessage(Client& client, std::string_view args);
    void updateMessageDetails(Client& client, std::string_view command, std::string_view args);
    void storeMessage(const Message& message);
    void changeMessage(Client& client, std::string_view command, std::string_view args);
    void setPresence(Client& client, std::string_view value);
    void setBlocked(Client& client, std::string_view peer, bool blocked);
    bool blocksSender(const Client* peer, std::string_view recipient, std::string_view sender) const;
    void search(Client& client, std::string_view prefix);
    void group(Client& client, std::string_view command, std::string_view args);
    void announceRoomPresence(const Client& client, std::string_view room, bool joined);
    void updateRoomMessage(Client& client, Message& message, std::string_view command, std::string_view value);
    void profile(Client& client, std::string_view command, std::string_view args);
    void history(Client& client, std::string_view peer);
    void handleFile(Client& client, std::string_view args);
    void beginFile(Client& client, std::string_view args);
    bool relayFile(const FileUpload& upload, std::string_view frame);
    void releaseFile(Client& sender, bool cancelled);
    void announceFileMessage(Client& sender, const FileUpload& upload);
    void stopFileTransfers(const Client& client, std::optional<std::string_view> room = {});
    Client* fileRecipient(int fd);
    Message findMessage(const Client& client, std::int64_t id) const;
};
