#pragma once

#include <cstdint>
#include <map>
#include <set>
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
    std::int64_t sentAt = 0;
    std::int64_t expiresAt = 0;
    std::string pollOptions{};
    bool publicPoll = false;
    bool attachment = false;
    std::set<std::string, std::less<>> roomAudience{};
    std::set<std::string, std::less<>> roomReaders{};
    std::map<std::string, std::string, std::less<>> roomReactions{};
    std::map<std::string, int, std::less<>> liveVotes{};
};

struct Profile {
    std::string username;
    std::string displayName;
    std::string bio;
    std::string avatar;
    std::string avatarImage;
};

class StorageError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

class ChatStorage {
public:
    virtual ~ChatStorage() = default;
    virtual bool authenticate(std::string_view username, std::string_view token) = 0;
    virtual Profile profile(std::string_view username) const = 0;
    virtual void updateProfile(const Profile& profile) = 0;
    virtual std::vector<std::string> findProfiles(std::string_view query) const = 0;
    virtual std::vector<std::string> blockedUsers(std::string_view user) const = 0;
    virtual bool hasBlocked(std::string_view owner, std::string_view peer) const = 0;
    virtual void setBlocked(std::string_view owner, std::string_view peer, bool blocked) = 0;
    virtual void insert(Message& message) = 0;
    virtual Message findMessage(std::int64_t id) const = 0;
    virtual void update(const Message& message) = 0;
    virtual std::vector<Message> history(std::string_view user, std::string_view peer, bool includePins) const = 0;
    virtual std::vector<Message> historyDay(std::string_view user, std::string_view peer,
                                    std::int64_t start, std::int64_t end) const = 0;
    virtual std::vector<Message> expiredMessages(std::int64_t now) const = 0;
    virtual std::int64_t nextExpiry() const = 0;
    virtual int timer(std::string_view conversation) const = 0;
    virtual void setTimer(std::string_view conversation, int seconds) = 0;
    virtual std::map<std::string, int, std::less<>> pollVotes(std::int64_t id) const = 0;
    virtual void setPollVote(std::int64_t id, std::string_view voter, int choice) = 0;
};

class Storage final : public ChatStorage {
public:
    explicit Storage(const char* path);
    ~Storage() override;
    Storage(const Storage&) = delete;
    Storage& operator=(const Storage&) = delete;

    bool authenticate(std::string_view username, std::string_view token) override;
    Profile profile(std::string_view username) const override;
    void updateProfile(const Profile& profile) override;
    std::vector<std::string> findProfiles(std::string_view query) const override;
    std::vector<std::string> blockedUsers(std::string_view user) const override;
    bool hasBlocked(std::string_view owner, std::string_view peer) const override;
    void setBlocked(std::string_view owner, std::string_view peer, bool blocked) override;
    void insert(Message& message) override;
    Message findMessage(std::int64_t id) const override;
    void update(const Message& message) override;
    std::vector<Message> history(std::string_view user, std::string_view peer, bool includePins) const override;
    std::vector<Message> historyDay(std::string_view user, std::string_view peer,
                                    std::int64_t start, std::int64_t end) const override;
    std::vector<Message> expiredMessages(std::int64_t now) const override;
    std::int64_t nextExpiry() const override;
    int timer(std::string_view conversation) const override;
    void setTimer(std::string_view conversation, int seconds) override;
    std::map<std::string, int, std::less<>> pollVotes(std::int64_t id) const override;
    void setPollVote(std::int64_t id, std::string_view voter, int choice) override;

private:
    sqlite3* db = nullptr;
    int lockFile = -1;
};
