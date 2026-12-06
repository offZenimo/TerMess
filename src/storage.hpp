#pragma once

#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

struct sqlite3;

struct Message {
    std::int64_t id = 0;
    std::string sender;
    std::string recipient;
    std::string body;
    std::int64_t replyTo = 0;
    int status = 0;
    bool deleted = false;
    bool pinned = false;
    std::string senderReaction{};
    std::string recipientReaction{};
    std::string forwardedFrom{};
};

struct Profile {
    std::string username;
    std::string displayName;
    std::string bio;
    std::string avatar;
};

class StorageError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

class Storage {
public:
    explicit Storage(const char* path);
    ~Storage();
    Storage(const Storage&) = delete;
    Storage& operator=(const Storage&) = delete;

    bool authenticate(std::string_view username, std::string_view token);
    Profile profile(std::string_view username) const;
    void updateProfile(const Profile& profile);
    std::vector<std::string> findProfiles(std::string_view query) const;
    std::vector<std::string> blockedUsers(std::string_view user) const;
    bool hasBlocked(std::string_view owner, std::string_view peer) const;
    void setBlocked(std::string_view owner, std::string_view peer, bool blocked);
    void insert(Message& message);
    Message findMessage(std::int64_t id) const;
    void update(const Message& message);
    std::vector<Message> history(std::string_view user, std::string_view peer, bool includePins) const;

private:
    sqlite3* db = nullptr;
    int lockFile = -1;
};
