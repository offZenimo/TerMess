#include "storage.hpp"
#include "protocol.hpp"

#include <sqlite3.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>

namespace {

class Statement {
public:
    Statement(sqlite3* db, const char* sql) : db(db) {
        if (sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr) != SQLITE_OK) {
            throw StorageError(sqlite3_errmsg(db));
        }
    }

    ~Statement() { sqlite3_finalize(stmt); }
    Statement(const Statement&) = delete;
    Statement& operator=(const Statement&) = delete;

    void bind(int index, std::string_view value) {
        verify(sqlite3_bind_text(stmt, index, value.empty() ? "" : value.data(),
                                 static_cast<int>(value.size()), SQLITE_TRANSIENT));
    }

    void bind(int index, std::int64_t value) {
        verify(sqlite3_bind_int64(stmt, index, value));
    }

    bool next() {
        const int result = sqlite3_step(stmt);
        if (result == SQLITE_ROW) {
            return true;
        }
        if (result != SQLITE_DONE) {
            throw StorageError(sqlite3_errmsg(db));
        }
        return false;
    }

    std::string string(int index) const {
        const auto* value = sqlite3_column_text(stmt, index);
        if (value == nullptr) {
            return {};
        }
        return {reinterpret_cast<const char*>(value), static_cast<std::size_t>(sqlite3_column_bytes(stmt, index))};
    }

    std::int64_t integer(int index) const { return sqlite3_column_int64(stmt, index); }

private:
    sqlite3* db;
    sqlite3_stmt* stmt = nullptr;

    void verify(int result) const {
        if (result != SQLITE_OK) {
            throw StorageError(sqlite3_errmsg(db));
        }
    }
};

void execute(sqlite3* db, const char* sql) {
    if (sqlite3_exec(db, sql, nullptr, nullptr, nullptr) != SQLITE_OK) {
        throw StorageError(sqlite3_errmsg(db));
    }
}

Message extractMessage(const Statement& row) {
    return {row.integer(0), row.string(1), row.string(2), row.string(3), row.integer(4),
            static_cast<int>(row.integer(5)), row.integer(6) != 0, row.integer(7) != 0,
            row.string(8), row.string(9), row.string(10), row.integer(11), row.integer(12), row.string(13), row.integer(14) != 0};
}

}  // namespace

Storage::Storage(const char* path) {
    struct stat properties{};
    if (lstat(path, &properties) == 0) {
        if (!S_ISREG(properties.st_mode) || properties.st_uid != geteuid() ||
            (properties.st_mode & (S_IRWXG | S_IRWXO)) != 0) {
            throw StorageError("Database must be a regular file owned by the current user with private permissions");
        }
    } else if (errno != ENOENT) {
        throw StorageError("Could not check database file permissions");
    }

    const std::string lockPath = std::string(path) + ".lock";
    lockFile = open(lockPath.c_str(), O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK, 0600);
    if (lockFile == -1) {
        throw StorageError("Could not open database lock");
    }
    try {
        struct stat lockProperties{};
        if (fstat(lockFile, &lockProperties) != 0 || !S_ISREG(lockProperties.st_mode) ||
            lockProperties.st_uid != geteuid() || (lockProperties.st_mode & (S_IRWXG | S_IRWXO)) != 0) {
            throw StorageError("Database lock must be a private regular file owned by the current user");
        }
        if (flock(lockFile, LOCK_EX | LOCK_NB) != 0) {
            throw StorageError("Could not lock database; it may already be in use by another server");
        }
        if (sqlite3_open_v2(path, &db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_NOFOLLOW,
                            nullptr) != SQLITE_OK) {
            throw StorageError(db == nullptr ? "Could not open database" : sqlite3_errmsg(db));
        }
        sqlite3_busy_timeout(db, 100);
        execute(db, "PRAGMA foreign_keys=ON");
        std::int64_t schema = 0;
        {
            Statement version(db, "PRAGMA user_version");
            if (!version.next() || version.integer(0) < 0 || version.integer(0) > 9) {
                throw StorageError("Unsupported database schema");
            }
            schema = version.integer(0);
        }
        if (schema == 0) {
            execute(db, R"SQL(
BEGIN;
CREATE TABLE IF NOT EXISTS accounts (
    username TEXT PRIMARY KEY NOT NULL,
    token TEXT NOT NULL,
    display_name TEXT NOT NULL DEFAULT '',
    bio TEXT NOT NULL DEFAULT '',
    avatar TEXT NOT NULL DEFAULT ''
);
CREATE TABLE IF NOT EXISTS messages (
    id INTEGER PRIMARY KEY,
    sender TEXT NOT NULL REFERENCES accounts(username),
    recipient TEXT NOT NULL REFERENCES accounts(username),
    body TEXT NOT NULL,
    reply_to INTEGER NOT NULL DEFAULT 0,
    status INTEGER NOT NULL DEFAULT 0 CHECK(status BETWEEN 0 AND 2),
    deleted INTEGER NOT NULL DEFAULT 0 CHECK(deleted IN (0, 1)),
    pinned INTEGER NOT NULL DEFAULT 0 CHECK(pinned IN (0, 1)),
    sender_reaction TEXT NOT NULL DEFAULT '',
    recipient_reaction TEXT NOT NULL DEFAULT '',
    forwarded_from TEXT NOT NULL DEFAULT ''
);
CREATE INDEX IF NOT EXISTS messages_conversation ON messages(sender, recipient, id);
CREATE INDEX messages_pinned ON messages(sender, recipient, id) WHERE pinned=1;
PRAGMA user_version=2;
COMMIT;
)SQL");
        } else if (schema == 1) {
            execute(db, R"SQL(
BEGIN;
ALTER TABLE messages ADD COLUMN pinned INTEGER NOT NULL DEFAULT 0 CHECK(pinned IN (0, 1));
ALTER TABLE messages ADD COLUMN sender_reaction TEXT NOT NULL DEFAULT '';
ALTER TABLE messages ADD COLUMN recipient_reaction TEXT NOT NULL DEFAULT '';
ALTER TABLE messages ADD COLUMN forwarded_from TEXT NOT NULL DEFAULT '';
CREATE INDEX messages_pinned ON messages(sender, recipient, id) WHERE pinned=1;
PRAGMA user_version=2;
COMMIT;
)SQL");
        }
        if (schema < 3) {
            execute(db, R"SQL(
BEGIN;
CREATE TABLE blocked_users (
    owner TEXT NOT NULL REFERENCES accounts(username),
    peer TEXT NOT NULL,
    PRIMARY KEY (owner, peer)
) WITHOUT ROWID;
PRAGMA user_version=3;
COMMIT;
)SQL");
        }
        if (schema < 4) {
            execute(db, R"SQL(
BEGIN;
ALTER TABLE messages ADD COLUMN sent_at INTEGER NOT NULL DEFAULT 0;
PRAGMA user_version=4;
COMMIT;
)SQL");
        }
        if (schema < 5) {
            execute(db, R"SQL(
BEGIN;
ALTER TABLE messages ADD COLUMN expires_at INTEGER NOT NULL DEFAULT 0;
CREATE INDEX messages_expiring ON messages(expires_at) WHERE expires_at > 0;
CREATE TABLE chat_timers (
    conversation TEXT PRIMARY KEY NOT NULL,
    seconds INTEGER NOT NULL CHECK(seconds BETWEEN 1 AND 86400)
) WITHOUT ROWID;
PRAGMA user_version=5;
COMMIT;
)SQL");
        }
        if (schema < 6) {
            execute(db, R"SQL(
BEGIN;
ALTER TABLE messages ADD COLUMN poll_options TEXT NOT NULL DEFAULT '';
CREATE TABLE poll_votes (
    message INTEGER NOT NULL REFERENCES messages(id),
    voter TEXT NOT NULL REFERENCES accounts(username),
    choice INTEGER NOT NULL CHECK(choice BETWEEN 0 AND 5),
    PRIMARY KEY (message, voter)
) WITHOUT ROWID;
PRAGMA user_version=6;
COMMIT;
)SQL");
        }
        if (schema < 7) {
            execute(db, R"SQL(
BEGIN;
CREATE INDEX messages_conversation_date ON messages(sender, recipient, sent_at, id);
PRAGMA user_version=7;
COMMIT;
)SQL");
        }
        if (schema < 8) {
            execute(db, R"SQL(
BEGIN;
ALTER TABLE messages ADD COLUMN public_poll INTEGER NOT NULL DEFAULT 0 CHECK(public_poll IN (0, 1));
PRAGMA user_version=8;
COMMIT;
)SQL");
        }
        if (schema < 9) {
            execute(db, R"SQL(
BEGIN;
ALTER TABLE accounts ADD COLUMN avatar_image TEXT NOT NULL DEFAULT '';
PRAGMA user_version=9;
COMMIT;
)SQL");
        }
    } catch (...) {
        sqlite3_close(db);
        close(lockFile);
        throw;
    }
}

Storage::~Storage() {
    sqlite3_close(db);
    close(lockFile);
}

bool Storage::authenticate(std::string_view username, std::string_view token) {
    Statement query(db, "SELECT token FROM accounts WHERE username=?");
    query.bind(1, username);
    if (query.next()) {
        const auto saved = query.string(0);
        if (saved.size() != token.size()) {
            return false;
        }
        unsigned difference = 0;
        for (std::size_t index = 0; index < token.size(); ++index) {
            difference |= static_cast<unsigned char>(saved[index] ^ token[index]);
        }
        return difference == 0;
    }
    Statement insert(db, "INSERT OR IGNORE INTO accounts(username, token) VALUES(?, ?)");
    insert.bind(1, username);
    insert.bind(2, token);
    insert.next();
    return sqlite3_changes(db) == 1;
}

Profile Storage::profile(std::string_view username) const {
    Statement query(db, "SELECT username, display_name, bio, avatar, avatar_image FROM accounts WHERE username=?");
    query.bind(1, username);
    return query.next() ? Profile{query.string(0), query.string(1), query.string(2), query.string(3), query.string(4)} : Profile{};
}

std::vector<std::string> Storage::blockedUsers(std::string_view user) const {
    Statement query(db, "SELECT peer FROM blocked_users WHERE owner=? ORDER BY peer");
    query.bind(1, user);
    std::vector<std::string> result;
    while (query.next()) {
        result.push_back(query.string(0));
    }
    return result;
}

bool Storage::hasBlocked(std::string_view owner, std::string_view peer) const {
    Statement query(db, "SELECT 1 FROM blocked_users WHERE owner=? AND peer=?");
    query.bind(1, owner);
    query.bind(2, peer);
    return query.next();
}

void Storage::setBlocked(std::string_view owner, std::string_view peer, bool blocked) {
    Statement query(db, blocked ? "INSERT OR IGNORE INTO blocked_users (owner, peer) VALUES(?, ?)"
                                : "DELETE FROM blocked_users WHERE owner=? AND peer=?");
    query.bind(1, owner);
    query.bind(2, peer);
    query.next();
}

void Storage::updateProfile(const Profile& profile) {
    Statement query(db, "UPDATE accounts SET display_name=?, bio=?, avatar=?, avatar_image=? WHERE username=?");
    query.bind(1, profile.displayName);
    query.bind(2, profile.bio);
    query.bind(3, profile.avatar);
    query.bind(4, profile.avatarImage);
    query.bind(5, profile.username);
    query.next();
}

std::vector<std::string> Storage::findProfiles(std::string_view prefix) const {
    Statement query(db, R"SQL(
SELECT username FROM accounts
WHERE substr(lower(username), 1, length(?1))=lower(?1)
   OR substr(lower(display_name), 1, length(?1))=lower(?1)
ORDER BY username LIMIT 20
)SQL");
    query.bind(1, prefix);
    std::vector<std::string> results;
    while (query.next()) {
        results.push_back(query.string(0));
    }
    return results;
}

void Storage::insert(Message& message) {
    Statement query(db, "INSERT INTO messages(sender, recipient, body, reply_to, forwarded_from, sent_at, expires_at, poll_options, public_poll) VALUES(?, ?, ?, ?, ?, ?, ?, ?, ?)");
    query.bind(1, message.sender);
    query.bind(2, message.recipient);
    query.bind(3, message.body);
    query.bind(4, message.replyTo);
    query.bind(5, message.forwardedFrom);
    query.bind(6, message.sentAt);
    query.bind(7, message.expiresAt);
    query.bind(8, message.pollOptions);
    query.bind(9, static_cast<int>(message.publicPoll));
    query.next();
    message.id = sqlite3_last_insert_rowid(db);
}

Message Storage::findMessage(std::int64_t id) const {
    Statement query(db, R"SQL(
SELECT id, sender, recipient, body, reply_to, status, deleted, pinned, sender_reaction, recipient_reaction, forwarded_from, sent_at, expires_at, poll_options, public_poll
FROM messages WHERE id=?
)SQL");
    query.bind(1, id);
    return query.next() ? extractMessage(query) : Message{};
}

void Storage::update(const Message& message) {
    Statement query(db, R"SQL(
UPDATE messages SET body=?, status=?, deleted=?, pinned=?, sender_reaction=?, recipient_reaction=?, expires_at=?, poll_options=? WHERE id=?
)SQL");
    query.bind(1, message.body);
    query.bind(2, message.status);
    query.bind(3, static_cast<int>(message.deleted));
    query.bind(4, static_cast<int>(message.pinned));
    query.bind(5, message.senderReaction);
    query.bind(6, message.recipientReaction);
    query.bind(7, message.expiresAt);
    query.bind(8, message.pollOptions);
    query.bind(9, message.id);
    query.next();
}

std::vector<Message> Storage::history(std::string_view user, std::string_view peer, bool includePins) const {
    Statement query(db, R"SQL(
WITH recent AS (
    SELECT id FROM messages
    WHERE (sender=?1 AND recipient=?2) OR (sender=?2 AND recipient=?1)
    ORDER BY id DESC LIMIT ?3
), pinned_messages AS (
    SELECT id FROM messages
    WHERE pinned=1 AND ((sender=?1 AND recipient=?2) OR (sender=?2 AND recipient=?1))
    ORDER BY id DESC LIMIT ?4
)
SELECT id, sender, recipient, body, reply_to, status, deleted, pinned, sender_reaction, recipient_reaction, forwarded_from, sent_at, expires_at, poll_options, public_poll
FROM messages
WHERE id IN (SELECT id FROM recent UNION SELECT id FROM pinned_messages)
ORDER BY id
)SQL");
    query.bind(1, user);
    query.bind(2, peer);
    query.bind(3, protocol::historyPageSize);
    query.bind(4, includePins ? protocol::pinnedHistorySize : 0);
    std::vector<Message> result;
    while (query.next()) {
        result.push_back(extractMessage(query));
    }
    return result;
}

std::vector<Message> Storage::historyDay(std::string_view user, std::string_view peer,
                                         std::int64_t start, std::int64_t end) const {
    Statement query(db, R"SQL(
SELECT id, sender, recipient, body, reply_to, status, deleted, pinned, sender_reaction, recipient_reaction, forwarded_from, sent_at, expires_at, poll_options, public_poll
FROM messages
WHERE ((sender=?1 AND recipient=?2) OR (sender=?2 AND recipient=?1))
  AND sent_at >= ?3 AND sent_at < ?4 AND deleted=0
ORDER BY sent_at, id LIMIT ?5
)SQL");
    query.bind(1, user);
    query.bind(2, peer);
    query.bind(3, start);
    query.bind(4, end);
    query.bind(5, protocol::historyPageSize);
    std::vector<Message> result;
    while (query.next()) result.push_back(extractMessage(query));
    return result;
}

std::vector<Message> Storage::expiredMessages(std::int64_t now) const {
    Statement query(db, R"SQL(
SELECT id, sender, recipient, body, reply_to, status, deleted, pinned, sender_reaction, recipient_reaction, forwarded_from, sent_at, expires_at, poll_options, public_poll
FROM messages WHERE expires_at > 0 AND expires_at <= ?
)SQL");
    query.bind(1, now);
    std::vector<Message> messages;
    while (query.next()) messages.push_back(extractMessage(query));
    return messages;
}

std::int64_t Storage::nextExpiry() const {
    Statement query(db, "SELECT expires_at FROM messages WHERE expires_at > 0 ORDER BY expires_at LIMIT 1");
    return query.next() ? query.integer(0) : 0;
}

int Storage::timer(std::string_view conversation) const {
    Statement query(db, "SELECT seconds FROM chat_timers WHERE conversation=?");
    query.bind(1, conversation);
    return query.next() ? static_cast<int>(query.integer(0)) : 0;
}

void Storage::setTimer(std::string_view conversation, int seconds) {
    if (seconds == 0) {
        Statement query(db, "DELETE FROM chat_timers WHERE conversation=?");
        query.bind(1, conversation);
        query.next();
    } else {
        Statement query(db, "INSERT OR REPLACE INTO chat_timers(conversation, seconds) VALUES(?, ?)");
        query.bind(1, conversation);
        query.bind(2, seconds);
        query.next();
    }
}

std::map<std::string, int, std::less<>> Storage::pollVotes(std::int64_t id) const {
    Statement query(db, "SELECT voter, choice FROM poll_votes WHERE message=?");
    query.bind(1, id);
    std::map<std::string, int, std::less<>> result;
    while (query.next()) result.emplace(query.string(0), static_cast<int>(query.integer(1)));
    return result;
}

void Storage::setPollVote(std::int64_t id, std::string_view voter, int choice) {
    Statement query(db, "INSERT OR REPLACE INTO poll_votes(message, voter, choice) VALUES(?, ?, ?)");
    query.bind(1, id);
    query.bind(2, voter);
    query.bind(3, choice);
    query.next();
}
