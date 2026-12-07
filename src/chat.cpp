#include "chat.hpp"
#include "protocol.hpp"

#include <algorithm>
#include <array>
#include <iostream>
#include <limits>
#include <utility>

namespace {

constexpr std::size_t maxPendingBytes = 64 * 1024;
constexpr std::size_t maxRecentMessages = 1024;
constexpr std::size_t maxRecentTimedMessages = 4096;
constexpr std::size_t maxRoomsPerClient = 16;

std::pair<std::string_view, std::string_view> split(std::string_view input) {
    const auto space = input.find(' ');
    if (space == std::string_view::npos) {
        return {input, {}};
    }
    return {input.substr(0, space), input.substr(space + 1)};
}

bool cleanText(std::string_view input) {
    return std::none_of(input.begin(), input.end(), [](unsigned char ch) {
        return ch < 0x20 || ch == 0x7f;
    });
}

bool hasContent(std::string_view input) {
    return input.find_first_not_of(' ') != std::string_view::npos;
}

bool parseId(std::string_view text, std::int64_t& id) {
    using Int = std::int64_t;
    return options::parseInteger(text, id, std::numeric_limits<Int>::min(), std::numeric_limits<Int>::max()) &&
           id != 0;
}

bool samePair(const Message& message, std::string_view a, std::string_view b) {
    return (message.sender == a && message.recipient == b) || (message.sender == b && message.recipient == a);
}

bool roomMessage(const Message& message) {
    return !message.recipient.empty() && message.recipient.front() == '#';
}

bool canAccessRoomMessage(const Client& client, const Message& message) {
    return client.chatActions3 && roomMessage(message) &&
        client.rooms.find(std::string_view(message.recipient).substr(1)) != client.rooms.end() &&
        message.roomAudience.find(client.name) != message.roomAudience.end();
}

std::string statusName(int status) {
    if (status == 2) {
        return "READ";
    }
    return status == 1 ? "DELIVERED" : "SENT";
}

std::string messageLine(const Message& message) {
    return std::to_string(message.id) + " " + message.sender + " " + std::to_string(message.replyTo) +
           " " + message.body;
}

std::int64_t unixSeconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

void queueExpiry(Client& client, const Message& message) {
    if (client.chatActions3 && message.expiresAt > 0) {
        client.queue("EXPIRES_AT " + std::to_string(message.id) + " " + std::to_string(message.expiresAt));
    }
}

void queueTimestamp(Client& client, const Message& message) {
    if (client.chatActions3 && message.sentAt > 0) {
        client.queue("SENT_AT " + std::to_string(message.id) + " " + std::to_string(message.sentAt));
    }
    queueExpiry(client, message);
}

std::string conversationKey(std::string_view first, std::string_view second, bool room) {
    if (room) return "R " + std::string(second);
    if (first > second) std::swap(first, second);
    return "U " + std::string(first) + " " + std::string(second);
}

void queueDetails(Client& client, const Message& message, bool includeEmpty = false) {
    if (!client.chatActions || message.deleted ||
        (!includeEmpty && !message.pinned && message.senderReaction.empty() && message.recipientReaction.empty() &&
            message.forwardedFrom.empty())) {
        return;
    }
    const auto wireValue = [](const std::string& value) { return value.empty() ? "-" : value; };
    const auto source = message.forwardedFrom == protocol::anonymousForward && !client.chatActions2
        ? "-" : wireValue(message.forwardedFrom);
    client.queue("DETAIL " + std::to_string(message.id) + " " + (message.pinned ? "1" : "0") + " " +
        wireValue(message.senderReaction) + " " + wireValue(message.recipientReaction) + " " +
        source);
}

bool startsWith(std::string_view name, std::string_view prefix) {
    const auto lower = [](unsigned char ch) { return ch >= 'A' && ch <= 'Z' ? ch + ('a' - 'A') : ch; };
    return name.size() >= prefix.size() && std::equal(prefix.begin(), prefix.end(), name.begin(),
        [lower](unsigned char a, unsigned char b) { return lower(a) == lower(b); });
}

}  // namespace

Chat::Chat(std::vector<Client>& clients, ChatStorage* storage, std::string_view roomToken)
    : clients(clients), storage(storage), roomToken(roomToken) {
    if (storage) nextExpiry = storage->nextExpiry();
}

bool Client::canQueue(std::string_view line) const {
    return line.size() + 1 <= maxPendingBytes - output.size();
}

bool Client::queue(std::string_view line) {
    if (!canQueue(line)) {
        disconnected = true;
        return false;
    }
    output.append(line);
    output.push_back('\n');
    return true;
}

Client* Chat::findClient(std::string_view name) {
    const auto peer = std::find_if(clients.begin(), clients.end(), [name](const Client& client) {
        return client.active() && client.name == name;
    });
    return peer == clients.end() ? nullptr : &*peer;
}

void Chat::registerClient(Client& client, std::string_view command, std::string_view args) {
    if (!client.name.empty()) {
        client.queue("ERR ALREADY_NAMED");
        return;
    }
    const auto [name, token] = split(args);
    const bool auth = command == "AUTH";
    if (!protocol::isValidName(name) || (!auth && name != args)) {
        client.queue("ERR INVALID_NAME");
        return;
    }
    if (std::any_of(clients.begin(), clients.end(), [name](const Client& peer) { return peer.name == name; })) {
        client.queue("ERR NAME_IN_USE");
        return;
    }
    if (auth) {
        if (storage == nullptr) {
            client.queue("ERR AUTH_UNAVAILABLE");
            return;
        }
        if (!protocol::isValidDeviceKey(token) || !storage->authenticate(name, token)) {
            client.queue("ERR AUTH_FAILED");
            return;
        }
        const auto blocked = storage->blockedUsers(name);
        client.blockedUsers.insert(blocked.begin(), blocked.end());
    } else if (storage != nullptr && !storage->profile(name).username.empty()) {
        client.queue("ERR AUTH_REQUIRED");
        return;
    }
    client.authenticated = auth;
    client.name = name;
    client.queue("OK NAME");
    std::clog << "Joined: " << name << '\n' << std::flush;
}

void Chat::sendPrivate(Client& client, std::string_view command, std::string_view args,
                       std::string_view forwardedFrom, std::string_view pollOptions, bool publicPoll) {
    auto [recipient, body] = split(args);
    std::int64_t replyTo = 0;
    int seconds = -1;
    if (command == "SEND_TTL") {
        const auto [duration, rest] = split(body);
        const auto [id, text] = split(rest);
        body = text;
        if (!client.chatActions3 || !options::parseInteger(duration, seconds, 0, 86400) ||
            (id != "0" && !parseId(id, replyTo))) {
            client.queue("ERR INVALID_TIMER");
            return;
        }
    } else if (command == "REPLY") {
        const auto [id, text] = split(body);
        body = text;
        if (!parseId(id, replyTo)) {
            client.queue("ERR INVALID_MESSAGE_ID");
            return;
        }
    }
    if (!protocol::isValidName(recipient) || !hasContent(body)) {
        client.queue("ERR USAGE_SEND");
        return;
    }
    if (!cleanText(body)) {
        client.queue("ERR INVALID_MESSAGE");
        return;
    }

    auto* peer = findClient(recipient);
    if (client.blockedUsers.find(recipient) != client.blockedUsers.end()) {
        client.queue("ERR CONTACT_BLOCKED");
        return;
    }
    if (blocksSender(peer, recipient, client.name)) {
        client.queue("ERR RECIPIENT_OFFLINE");
        return;
    }
    const bool durable = client.authenticated && !storage->profile(recipient).username.empty();
    if (seconds < 0) seconds = timerSeconds(client, recipient, false);
    if (seconds > 0 && !durable && recent.size() >= maxRecentTimedMessages) {
        client.queue("ERR TIMER_LIMIT");
        return;
    }
    if (command == "SEND" && !durable && seconds == 0) {
        if (peer == nullptr || !peer->queue("MSG " + client.name + " " + std::string(body))) {
            client.queue("ERR RECIPIENT_OFFLINE");
        } else {
            client.queue("OK SEND");
        }
        return;
    }

    if (peer == nullptr && !durable) {
        client.queue("ERR RECIPIENT_OFFLINE");
        return;
    }
    if (replyTo != 0) {
        const auto parent = findMessage(client, replyTo);
        if (parent.id == 0 || parent.deleted || !samePair(parent, client.name, recipient)) {
            client.queue("ERR MESSAGE_NOT_FOUND");
            return;
        }
    }

    Message message{0, client.name, std::string(recipient), std::string(body), replyTo};
    message.forwardedFrom = forwardedFrom;
    message.pollOptions = pollOptions;
    message.publicPoll = publicPoll;
    message.sentAt = unixSeconds();
    if (seconds > 0) message.expiresAt = message.sentAt + seconds;
    if (durable) {
        storage->insert(message);
    } else {
        message.id = nextGuestId--;
    }
    if (peer != nullptr && !peer->queue("MSG2 " + messageLine(message)) && !durable) {
        client.queue("ERR RECIPIENT_OFFLINE");
        return;
    }
    if (!durable) remember(message);
    scheduleExpiry(message);
    const auto id = std::to_string(message.id);
    if (client.chatActions && !message.forwardedFrom.empty()) {
        client.queue("FORWARDED " + id + " " + message.body);
    }
    client.queue("STATE " + id + " SENT");
    queueTimestamp(client, message);
    queueDetails(client, message);
    queuePoll(client, message);
    if (peer != nullptr && peer != &client && peer->active()) {
        queueTimestamp(*peer, message);
        queueDetails(*peer, message);
        queuePoll(*peer, message);
    }
}

Message Chat::findMessage(const Client& client, std::int64_t id) const {
    if (id > 0) {
        return client.authenticated ? storage->findMessage(id) : Message{};
    }
    const auto record = std::find_if(recent.begin(), recent.end(),
        [id](const Message& entry) { return entry.id == id; });
    return record == recent.end() ? Message{} : *record;
}

void Chat::storeMessage(const Message& message) {
    if (message.id > 0) {
        storage->update(message);
    } else {
        const auto record = std::find_if(recent.begin(), recent.end(),
            [&message](const Message& entry) { return entry.id == message.id; });
        *record = message;
    }
}

void Chat::forwardMessage(Client& client, std::string_view args, bool room) {
    const auto [recipient, tail] = split(args);
    const auto [idText, mode] = split(tail);
    std::int64_t id = 0;
    if (!protocol::isValidName(recipient) || !parseId(idText, id)) {
        client.queue("ERR INVALID_MESSAGE_ID");
        return;
    }
    if (!mode.empty() && mode != "anonymous") {
        client.queue("ERR INVALID_FORWARD_MODE");
        return;
    }
    const auto message = findMessage(client, id);
    if (message.id == 0 || message.deleted || message.attachment || (roomMessage(message) ? !canAccessRoomMessage(client, message) :
        message.sender != client.name && message.recipient != client.name)) {
        client.queue("ERR MESSAGE_NOT_FOUND");
        return;
    }
    const std::string_view source = message.forwardedFrom.empty() ? message.sender : message.forwardedFrom;
    const auto author = mode == "anonymous" ? protocol::anonymousForward : source;
    if (room) group(client, "POST_FORWARD", std::string(recipient) + " 0 " + message.body, {}, false, author);
    else sendPrivate(client, "SEND2", std::string(recipient) + " " + message.body, author);
}

void Chat::updateMessageDetails(Client& client, std::string_view command, std::string_view args) {
    const auto [idText, reaction] = split(args);
    std::int64_t id = 0;
    if (!parseId(idText, id)) {
        client.queue("ERR INVALID_MESSAGE_ID");
        return;
    }
    auto message = findMessage(client, id);
    if (roomMessage(message)) {
        updateRoomMessage(client, message, command, reaction);
        return;
    }
    const bool sender = message.sender == client.name;
    if (message.id == 0 || message.deleted || (!sender && message.recipient != client.name)) {
        client.queue("ERR MESSAGE_NOT_FOUND");
        return;
    }

    if (command == "REACT") {
        if (reaction != "-" && protocol::reactionEmoji(reaction).empty()) {
            client.queue("ERR INVALID_REACTION");
            return;
        }
        (sender ? message.senderReaction : message.recipientReaction) = reaction == "-" ? std::string_view{} : reaction;
    } else if (reaction.empty()) {
        message.pinned = command == "PIN";
    } else {
        client.queue("ERR INVALID_MESSAGE");
        return;
    }

    storeMessage(message);
    queueDetails(client, message, true);
    if (auto* peer = findClient(sender ? message.recipient : message.sender); peer != nullptr && peer != &client) {
        queueDetails(*peer, message, true);
    }
    client.queue("OK " + std::string(command) + " " + std::to_string(id));
}

void Chat::changeMessage(Client& client, std::string_view command, std::string_view args) {
    const auto [idText, body] = split(args);
    std::int64_t id = 0;
    if (!parseId(idText, id)) {
        client.queue("ERR INVALID_MESSAGE_ID");
        return;
    }
    auto message = findMessage(client, id);
    if (roomMessage(message)) {
        updateRoomMessage(client, message, command, body);
        return;
    }
    if (command == "READERS") {
        client.queue("ERR MESSAGE_NOT_FOUND");
        return;
    }
    const bool receipt = command == "ACK" || command == "READ";
    if (message.id == 0 || (receipt ? message.recipient : message.sender) != client.name) {
        client.queue("ERR MESSAGE_NOT_FOUND");
        return;
    }

    std::string event;
    if (receipt) {
        const int status = command == "READ" ? 2 : 1;
        if (!body.empty() || (message.deleted && status > message.status)) {
            client.queue("ERR INVALID_MESSAGE");
            return;
        }
        if (status > message.status) {
            message.status = status;
            event = "STATE " + std::to_string(id) + " " + statusName(status);
        }
    } else if (command == "EDIT") {
        if (message.deleted || message.attachment || !message.pollOptions.empty() || !hasContent(body) || !cleanText(body)) {
            client.queue("ERR INVALID_MESSAGE");
            return;
        }
        message.body = body;
        event = "EDITED " + std::to_string(id) + " " + message.body;
    } else {
        if (!body.empty()) {
            client.queue("ERR INVALID_MESSAGE");
            return;
        }
        if (!message.deleted) {
            message.deleted = true;
            message.body.clear();
            message.pinned = false;
            message.senderReaction.clear();
            message.recipientReaction.clear();
            message.forwardedFrom.clear();
            message.expiresAt = 0;
            message.pollOptions.clear();
            message.liveVotes.clear();
            event = "DELETED " + std::to_string(id);
        }
    }

    if (!event.empty()) {
        storeMessage(message);
        if (auto* peer = findClient(receipt ? message.sender : message.recipient); peer != nullptr) {
            peer->queue(event);
        }
    }
    if (command != "ACK") {
        client.queue("OK " + std::string(command) + " " + std::to_string(id));
    }
}

void Chat::setPresence(Client& client, std::string_view value) {
    if (value != "online" && value != "away" && value != "busy") {
        client.queue("ERR INVALID_STATUS");
        return;
    }
    client.presence = value;
    client.queue("OK STATUS");
}

bool Chat::blocksSender(const Client* peer, std::string_view recipient, std::string_view sender) const {
    return peer ? peer->blockedUsers.find(sender) != peer->blockedUsers.end()
                : storage != nullptr && storage->hasBlocked(recipient, sender);
}

void Chat::setBlocked(Client& client, std::string_view peer, bool blocked) {
    if (!protocol::isValidName(peer) || peer == client.name) {
        client.queue("ERR INVALID_BLOCK_TARGET");
        return;
    }
    const auto entry = client.blockedUsers.find(peer);
    if (blocked && entry == client.blockedUsers.end() && client.blockedUsers.size() >= protocol::maxBlockedUsers) {
        client.queue("ERR BLOCK_LIST_FULL");
        return;
    }
    if (client.authenticated) {
        storage->setBlocked(client.name, peer, blocked);
    }
    if (blocked) {
        client.blockedUsers.emplace(peer);
    } else if (entry != client.blockedUsers.end()) {
        client.blockedUsers.erase(entry);
    }
    client.queue(std::string(blocked ? "OK BLOCK " : "OK UNBLOCK ") + std::string(peer));
}

void Chat::search(Client& client, std::string_view prefix) {
    if (!hasContent(prefix) || prefix.size() > 64 || !cleanText(prefix)) {
        client.queue("ERR INVALID_QUERY");
        return;
    }
    std::set<std::string> matches;
    if (storage != nullptr) {
        const auto saved = storage->findProfiles(prefix);
        matches.insert(saved.begin(), saved.end());
    }
    for (const auto& peer : clients) {
        if (!peer.name.empty() && peer.active() && startsWith(peer.name, prefix)) {
            matches.insert(peer.name);
        }
    }
    std::size_t count = 0;
    for (const auto& name : matches) {
        const auto* peer = findClient(name);
        client.queue("USER " + name + " " + (peer == nullptr ? "offline" : peer->presence));
        if (++count == 20) {
            break;
        }
    }
    client.queue("OK FIND");
}

void Chat::group(Client& client, std::string_view command, std::string_view args, std::string_view pollOptions, bool publicPoll, std::string_view forwardedFrom) {
    const auto [room, content] = split(args);
    const bool overrideTimer = command == "POST_TTL";
    const bool modern = command == "POST2" || command == "POST_POLL" || command == "POST_FORWARD" || overrideTimer;
    if (!protocol::isValidName(room) || (command != "POST" && !modern && room != args)) {
        client.queue("ERR INVALID_ROOM");
        return;
    }
    const auto membership = client.rooms.find(room);
    if (command == "JOIN") {
        if (membership == client.rooms.end() && client.rooms.size() == maxRoomsPerClient) {
            client.queue("ERR ROOM_LIMIT");
            return;
        }
        const auto inserted = client.rooms.emplace(room).second;
        if (inserted) announceRoomPresence(client, room, true);
    } else if (membership == client.rooms.end()) {
        client.queue("ERR NOT_IN_ROOM");
        return;
    } else if (command == "LEAVE") {
        client.rooms.erase(membership);
        stopFileTransfers(client, room);
        announceRoomPresence(client, room, false);
        if (std::none_of(clients.begin(), clients.end(), [room](const Client& peer) {
            return peer.active() && peer.rooms.find(room) != peer.rooms.end();
        })) liveTimers.erase(conversationKey({}, room, true));
        for (auto& message : recent) {
            if (roomMessage(message) && std::string_view(message.recipient).substr(1) == room) {
                message.roomAudience.erase(client.name);
            }
        }
    } else if (command == "MEMBERS") {
        for (const auto& peer : clients) {
            if (peer.active() && peer.rooms.find(room) != peer.rooms.end()) {
                if (!client.queue("MEMBER " + std::string(room) + " " + peer.name)) return;
            }
        }
    } else {
        auto body = content;
        std::int64_t replyTo = 0;
        int seconds = timerSeconds(client, room, true);
        if (overrideTimer) {
            const auto [duration, rest] = split(body);
            body = rest;
            if (!options::parseInteger(duration, seconds, 0, 86400)) {
                client.queue("ERR INVALID_TIMER");
                return;
            }
        }
        if (modern) {
            const auto [parentId, text] = split(body);
            body = text;
            if (!client.chatActions3 || (parentId != "0" && !parseId(parentId, replyTo))) {
                client.queue("ERR INVALID_MESSAGE_ID");
                return;
            }
            if (replyTo != 0) {
                const auto parent = findMessage(client, replyTo);
                if (!canAccessRoomMessage(client, parent) || parent.deleted ||
                    std::string_view(parent.recipient).substr(1) != room) {
                    client.queue("ERR MESSAGE_NOT_FOUND");
                    return;
                }
            }
        }
        if (!hasContent(body) || !cleanText(body)) {
            client.queue("ERR INVALID_MESSAGE");
            return;
        }
        if (seconds > 0 && recent.size() >= maxRecentTimedMessages) {
            client.queue("ERR TIMER_LIMIT");
            return;
        }
        Message message{0, client.name, "#" + std::string(room), std::string(body), replyTo};
        message.pollOptions = pollOptions;
        message.publicPoll = publicPoll;
        message.forwardedFrom = forwardedFrom;
        message.sentAt = unixSeconds();
        if (seconds > 0) message.expiresAt = message.sentAt + seconds;
        const auto legacy = "ROOM " + std::string(room) + " " + client.name + " " + std::string(body);
        std::string event;
        for (auto& peer : clients) {
            if (peer.active() && peer.rooms.find(room) != peer.rooms.end()) {
                if (peer.chatActions3 && (&peer != &client || modern)) {
                    if (message.id == 0) {
                        message.id = nextGuestId--;
                        event = "ROOM2 " + std::string(room) + " " + std::to_string(message.id) + " " +
                            client.name + " " + std::to_string(replyTo) + " " +
                            std::to_string(message.sentAt) + " " + message.body;
                    }
                    if (peer.queue(event)) {
                        message.roomAudience.insert(peer.name);
                        if (!message.forwardedFrom.empty()) peer.queue("ROOM_FORWARD " + std::to_string(message.id) +
                            " " + message.forwardedFrom);
                        queueExpiry(peer, message);
                        queuePoll(peer, message);
                    }
                } else if (&peer != &client) {
                    peer.queue(legacy);
                }
            }
        }
        if (!message.roomAudience.empty()) {
            scheduleExpiry(message);
            remember(std::move(message));
        }
    }
    client.queue("OK " + std::string(command) + " " + std::string(room));
}

void Chat::announceRoomPresence(const Client& client, std::string_view room, bool joined) {
    const auto event = "ROOM_MEMBER " + std::string(room) + (joined ? " JOIN " : " LEAVE ") + client.name;
    for (auto& peer : clients) {
        if (&peer != &client && peer.chatActions3 && peer.active() && peer.rooms.find(room) != peer.rooms.end()) {
            peer.queue(event);
        }
    }
}

void Chat::updateRoomMessage(Client& client, Message& message, std::string_view command, std::string_view value) {
    const bool author = message.sender == client.name;
    if (!canAccessRoomMessage(client, message) || message.deleted ||
        ((command == "EDIT" || command == "DELETE") && !author)) {
        client.queue("ERR MESSAGE_NOT_FOUND");
        return;
    }
    const auto id = std::to_string(message.id);
    if (command == "READERS") {
        for (const auto& name : message.roomReaders) {
            if (!client.queue("READER " + id + " " + name)) return;
        }
    } else if (command == "READ" || command == "ACK") {
        if (!value.empty()) {
            client.queue("ERR INVALID_MESSAGE");
            return;
        }
        if (command == "READ" && !author && message.roomReaders.insert(client.name).second) {
            storeMessage(message);
        }
    } else {
        std::string event;
        if (command == "REACT" && (value == "-" || !protocol::reactionEmoji(value).empty())) {
            if (value == "-") message.roomReactions.erase(client.name);
            else message.roomReactions[client.name] = value;
        } else if ((command == "PIN" || command == "UNPIN") && value.empty()) {
            message.pinned = command == "PIN";
        } else if (command == "DELETE" && value.empty()) {
            message.deleted = true;
            message.body.clear();
            message.pinned = false;
            message.roomReactions.clear();
            message.expiresAt = 0;
            message.pollOptions.clear();
            message.liveVotes.clear();
            event = "DELETED " + id;
        } else if (command == "EDIT" && !message.attachment && message.pollOptions.empty() &&
                   hasContent(value) && cleanText(value)) {
            message.body = value;
            event = "EDITED " + id + " " + message.body;
        } else {
            client.queue("ERR INVALID_MESSAGE");
            return;
        }
        storeMessage(message);
        std::set<std::string> emoji;
        for (const auto& reaction : message.roomReactions) emoji.insert(reaction.second);
        std::string codes;
        for (const auto& reaction : emoji) codes += " " + reaction;
        for (auto& peer : clients) {
            if (peer.active() && canAccessRoomMessage(peer, message)) {
                const auto reaction = message.roomReactions.find(peer.name);
                peer.queue(event.empty() ? "ROOM_DETAIL " + id + (message.pinned ? " 1 " : " 0 ") +
                    (reaction == message.roomReactions.end() ? "-" : reaction->second) + codes : event);
            }
        }
    }
    if (command != "ACK") client.queue("OK " + std::string(command) + " " + id);
}

void Chat::announceFileMessage(Client& sender, const FileUpload& upload) {
    Message message{0, sender.name, upload.room.empty() ? upload.target : "#" + upload.room, {}};
    message.attachment = true;
    message.sentAt = unixSeconds();
    const auto seconds = timerSeconds(sender, upload.target, !upload.room.empty());
    if (seconds > 0) message.expiresAt = message.sentAt + seconds;
    const auto notify = [&](Client& peer) {
        if (!peer.active() || !peer.chatActions3) return;
        if (message.id == 0) message.id = nextGuestId--;
        auto event = "FILE_MESSAGE " + std::to_string(upload.id) + " " + std::to_string(message.id) +
            " " + std::to_string(message.sentAt);
        if (upload.group && peer.fileBatches) event += " " + std::to_string(upload.group);
        if (peer.queue(event) && !upload.room.empty()) message.roomAudience.insert(peer.name);
        queueExpiry(peer, message);
    };
    notify(sender);
    for (const int fd : upload.recipients) {
        if (auto* peer = fileRecipient(fd); peer != nullptr && peer != &sender) notify(*peer);
    }
    if (message.id != 0) {
        scheduleExpiry(message);
        remember(std::move(message));
    }
}

void Chat::remember(Message message) {
    if (recent.size() >= maxRecentMessages) {
        const auto available = std::find_if(recent.begin(), recent.end(),
            [](const Message& entry) { return entry.expiresAt == 0; });
        if (available != recent.end()) recent.erase(available);
        else if (message.expiresAt == 0) return;
    }
    recent.push_back(std::move(message));
}

void Chat::scheduleExpiry(const Message& message) {
    if (message.expiresAt > 0 && (nextExpiry == 0 || message.expiresAt < nextExpiry)) {
        nextExpiry = message.expiresAt;
    }
}

void Chat::expireMessages() {
    const auto now = unixSeconds();
    if (nextExpiry == 0 || nextExpiry > now) return;
    nextExpiry = 0;
    const auto expire = [this, now](Message& entry) {
        if (entry.expiresAt == 0 || entry.expiresAt > now) {
            scheduleExpiry(entry);
            return;
        }
        entry.expiresAt = 0;
        entry.deleted = true;
        entry.body.clear();
        entry.pinned = false;
        entry.senderReaction.clear();
        entry.recipientReaction.clear();
        entry.roomReactions.clear();
        entry.pollOptions.clear();
        entry.liveVotes.clear();
        const auto event = "DELETED " + std::to_string(entry.id);
        if (entry.id > 0) storage->update(entry);
        for (auto& peer : clients) {
            const bool receives = roomMessage(entry) ? canAccessRoomMessage(peer, entry) :
                (peer.name == entry.sender || peer.name == entry.recipient) &&
                (entry.id < 0 || peer.authenticated);
            if (peer.active() && receives) peer.queue(event);
        }
    };
    for (auto& entry : recent) expire(entry);
    if (storage != nullptr) {
        try {
            for (auto& entry : storage->expiredMessages(now)) expire(entry);
            if (const auto next = storage->nextExpiry(); next > 0 && (nextExpiry == 0 || next < nextExpiry)) {
                nextExpiry = next;
            }
        } catch (const StorageError& error) {
            std::clog << "Storage failure expiring messages: " << error.what() << '\n' << std::flush;
            if (nextExpiry == 0 || nextExpiry > now + 1) nextExpiry = now + 1;
        }
    }
}

void Chat::createPoll(Client& client, std::string_view args) {
    const auto [kind, rest] = split(args);
    const auto [target, definition] = split(rest);
    const auto separator = definition.find('|');
    const bool room = kind == "ROOM" || kind == "ROOM_PUBLIC";
    const bool publicPoll = kind == "ROOM_PUBLIC" || kind == "USER_PUBLIC";
    if ((!room && kind != "USER" && kind != "USER_PUBLIC") || !protocol::isValidName(target) ||
        separator == std::string_view::npos || separator > 200 || definition.size() > 720 ||
        !cleanText(definition) || !hasContent(definition.substr(0, separator))) {
        client.queue("ERR INVALID_POLL");
        return;
    }
    const auto question = definition.substr(0, separator);
    const auto choices = definition.substr(separator + 1);
    auto remaining = choices;
    std::set<std::string_view> unique;
    for (;;) {
        const auto bar = remaining.find('|');
        const auto choice = remaining.substr(0, bar);
        if (!hasContent(choice) || choice.size() > 100 || !unique.insert(choice).second || unique.size() > 6) {
            client.queue("ERR INVALID_POLL");
            return;
        }
        if (bar == std::string_view::npos) break;
        remaining.remove_prefix(bar + 1);
    }
    if (unique.size() < 2) {
        client.queue("ERR INVALID_POLL");
        return;
    }
    if (room) group(client, "POST_POLL", std::string(target) + " 0 " + std::string(question), choices, publicPoll);
    else sendPrivate(client, "SEND2", std::string(target) + " " + std::string(question), {}, choices, publicPoll);
}

void Chat::voteInPoll(Client& client, std::string_view args) {
    const auto [identifier, option] = split(args);
    std::int64_t id = 0;
    int choice = -1;
    if (!parseId(identifier, id) || !options::parseInteger(option, choice, 0, 5)) {
        client.queue("ERR INVALID_POLL");
        return;
    }
    auto message = findMessage(client, id);
    const auto permitted = [&message](const Client& peer) {
        return roomMessage(message) ? canAccessRoomMessage(peer, message) :
            (message.sender == peer.name || message.recipient == peer.name);
    };
    if (message.id == 0 || message.deleted || message.pollOptions.empty() || !permitted(client)) {
        client.queue("ERR MESSAGE_NOT_FOUND");
        return;
    }
    if (choice > std::count(message.pollOptions.begin(), message.pollOptions.end(), '|')) {
        client.queue("ERR INVALID_POLL");
        return;
    }
    if (message.id > 0) storage->setPollVote(id, client.name, choice);
    else {
        message.liveVotes[client.name] = choice;
        storeMessage(message);
    }
    for (auto& peer : clients) {
        if (peer.active() && permitted(peer)) queuePoll(peer, message);
    }
    client.queue("OK VOTE " + std::to_string(id));
}

void Chat::listPollVoters(Client& client, std::string_view args) {
    std::int64_t id = 0;
    const auto [identifier, option] = split(args);
    int choice = -1;
    if (!parseId(identifier, id) || !options::parseInteger(option, choice, 0, 5)) {
        client.queue("ERR INVALID_POLL");
        return;
    }
    const auto message = findMessage(client, id);
    const auto permitted = roomMessage(message) ? canAccessRoomMessage(client, message) :
        (message.sender == client.name || message.recipient == client.name);
    if (!permitted || message.deleted || message.pollOptions.empty() || !message.publicPoll ||
        choice > std::count(message.pollOptions.begin(), message.pollOptions.end(), '|')) {
        client.queue("ERR INVALID_POLL");
        return;
    }
    const auto votes = message.id > 0 ? storage->pollVotes(id) : message.liveVotes;
    const auto prefix = "POLL_VOTER " + std::string(identifier) + " ";
    for (const auto& vote : votes) {
        if (vote.second == choice && !client.queue(prefix + vote.first)) return;
    }
    client.queue("OK POLL_VOTERS " + std::string(identifier));
}

void Chat::queuePoll(Client& client, const Message& message) const {
    if (!client.chatActions3 || message.deleted || message.pollOptions.empty()) return;
    const auto votes = message.id > 0 ? storage->pollVotes(message.id) : message.liveVotes;
    std::array<unsigned, 6> totals{};
    for (const auto& vote : votes) ++totals.at(static_cast<std::size_t>(vote.second));
    const auto own = votes.find(client.name);
    auto event = "POLL_STATE " + std::to_string(message.id) + " " +
        std::to_string(own == votes.end() ? -1 : own->second);
    const auto options = 1 + std::count(message.pollOptions.begin(), message.pollOptions.end(), '|');
    for (std::size_t i = 0; i < static_cast<std::size_t>(options); ++i) {
        event += " " + std::to_string(totals.at(i));
    }
    client.queue(event + " |" + message.pollOptions);
    if (message.publicPoll) client.queue("POLL_PUBLIC " + std::to_string(message.id));
}

int Chat::timerSeconds(const Client& client, std::string_view target, bool room) const {
    const auto key = conversationKey(client.name, target, room);
    if (!room && client.authenticated && !storage->profile(target).username.empty()) return storage->timer(key);
    const auto found = liveTimers.find(key);
    return found == liveTimers.end() ? 0 : found->second;
}

void Chat::configureTimer(Client& client, std::string_view args) {
    const auto [kind, rest] = split(args);
    const auto [target, seconds] = split(rest);
    const bool room = kind == "ROOM";
    int duration = 0;
    if ((!room && kind != "USER") || !protocol::isValidName(target) ||
        (!seconds.empty() && !options::parseInteger(seconds, duration, 0, 86400))) {
        client.queue("ERR INVALID_TIMER");
        return;
    }
    if (room && client.rooms.find(target) == client.rooms.end()) {
        client.queue("ERR NOT_IN_ROOM");
        return;
    }
    const auto reply = [&](Client& peer, std::string_view name, int value) {
        peer.queue("TIMER " + std::string(kind) + " " + std::string(name) + " " + std::to_string(value));
    };
    if (seconds.empty()) {
        reply(client, target, timerSeconds(client, target, room));
    } else {
        const bool durable = !room && client.authenticated && !storage->profile(target).username.empty();
        if (!room && !durable && findClient(target) == nullptr) {
            client.queue("ERR RECIPIENT_OFFLINE");
            return;
        }
        const auto key = conversationKey(client.name, target, room);
        if (durable) storage->setTimer(key, duration);
        else if (duration == 0) liveTimers.erase(key);
        else if (liveTimers.size() < 4096 || liveTimers.find(key) != liveTimers.end()) liveTimers[key] = duration;
        else {
            client.queue("ERR TIMER_LIMIT");
            return;
        }
        reply(client, target, duration);
        for (auto& peer : clients) {
            if (&peer != &client && peer.active() && peer.chatActions3 &&
                (room ? peer.rooms.find(target) != peer.rooms.end() : peer.name == target)) {
                reply(peer, room ? target : std::string_view(client.name), duration);
            }
        }
    }
    client.queue("OK CHAT_TTL");
}
void Chat::profileImage(Client& client, std::string_view args) {
    if (!client.authenticated || !storage) {
        client.queue("ERR AUTH_REQUIRED");
        return;
    }
    const auto [operation, chunk] = split(args);
    if (operation == "BEGIN" && chunk.empty()) {
        client.avatarDraft.emplace();
    } else if (operation == "CHUNK" && client.avatarDraft && !chunk.empty() && chunk.size() <= protocol::avatarChunkBytes &&
               client.avatarDraft->size() + chunk.size() <= protocol::maxAvatarBase64Bytes &&
               chunk.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/=") ==
                   std::string_view::npos) {
        client.avatarDraft->append(chunk);
    } else if (operation == "END" && client.avatarDraft && chunk.empty()) {
        auto image = std::move(*client.avatarDraft);
        client.avatarDraft.reset();
        const auto padding = image.find('=');
        if (image.size() < 8 || image.substr(0, 4) != "/9j/" || image.size() % 4 != 0 ||
            (padding != std::string::npos && (image.size() - padding > 2 ||
                image.find_first_not_of('=', padding) != std::string::npos))) {
            client.queue("ERR INVALID_PROFILE");
            return;
        }
        auto record = storage->profile(client.name);
        record.avatar.clear();
        record.avatarImage = std::move(image);
        storage->updateProfile(record);
    } else {
        client.avatarDraft.reset();
        client.queue("ERR INVALID_PROFILE");
        return;
    }
    client.queue("OK SETPROFILE");
}

void Chat::profile(Client& client, std::string_view command, std::string_view args) {
    if (storage == nullptr) {
        client.queue("ERR AUTH_UNAVAILABLE");
        return;
    }
    if (command == "PROFILE" || command == "PROFILE2") {
        const auto record = storage->profile(args.empty() ? std::string_view(client.name) : args);
        if (record.username.empty()) {
            client.queue("ERR USER_NOT_FOUND");
            return;
        }
        client.queue("PROFILE " + record.username + "\t" + record.displayName + "\t" + record.bio + "\t" + record.avatar);
        if (command == "PROFILE2") {
            for (std::size_t offset = 0; offset < record.avatarImage.size(); offset += protocol::avatarChunkBytes) {
                if (!client.queue("PROFILE_IMAGE " + record.avatarImage.substr(offset, protocol::avatarChunkBytes))) return;
            }
            client.queue("OK PROFILE2");
        }
        return;
    }
    if (!client.authenticated) {
        client.queue("ERR AUTH_REQUIRED");
        return;
    }
    const auto [field, value] = split(args);
    auto record = storage->profile(client.name);
    if (!cleanText(value) || value.size() > 240) {
        client.queue("ERR INVALID_PROFILE");
        return;
    }
    if (field == "display" && value.size() <= 64) {
        record.displayName = value;
    } else if (field == "bio") {
        record.bio = value;
    } else if (field == "avatar" && (value.empty() || (value.substr(0, 8) == "https://" && value.size() > 8 &&
                                                      value.find(' ') == std::string_view::npos))) {
        record.avatar = value;
        record.avatarImage.clear();
    } else {
        client.queue("ERR INVALID_PROFILE");
        return;
    }
    storage->updateProfile(record);
    client.queue("OK SETPROFILE");
}

void Chat::history(Client& client, std::string_view args, bool byDay) {
    if (!client.authenticated) {
        client.queue("ERR AUTH_REQUIRED");
        return;
    }
    const auto [peer, range] = split(args);
    const auto [from, to] = split(range);
    std::int64_t start = 0;
    std::int64_t end = 0;
    constexpr std::int64_t endOfYear9999 = 253402300800;
    if (!protocol::isValidName(peer) || (!byDay && peer != args) ||
        (byDay && (!options::parseInteger(from, start, std::int64_t{1}, endOfYear9999) ||
                   !options::parseInteger(to, end, std::int64_t{1}, endOfYear9999) ||
                   end <= start || end - start > 26 * 3600))) {
        client.queue("ERR USAGE_HISTORY");
        return;
    }
    const auto records = byDay ? storage->historyDay(client.name, peer, start, end) :
                                 storage->history(client.name, peer, client.chatActions);
    for (const auto& message : records) {
        client.queue("HISTORY " + std::to_string(message.id) + " " + message.sender + " " + message.recipient +
                     " " + std::to_string(message.replyTo) + " " + statusName(message.status) +
                     (message.deleted ? " DELETED" : " BODY " + message.body));
        queueTimestamp(client, message);
        queueDetails(client, message);
        queuePoll(client, message);
    }
    client.queue(byDay ? "OK HISTORY_DAY" : "OK HISTORY");
}

void Chat::handle(Client& client, std::string_view line) {
    const auto [command, args] = split(line);
    try {
        if (line == "QUIT") {
            client.queue("BYE");
            client.closeAfterWrite = true;
        } else if (client.name.empty() && !roomToken.empty()) {
            const auto [token, nickname] = split(args);
            if (command != "INVITE" || token.size() != roomToken.size() ||
                CRYPTO_memcmp(token.data(), roomToken.data(), token.size()) != 0) {
                client.queue("ERR INVITE_REQUIRED");
                client.closeAfterWrite = true;
            } else {
                registerClient(client, "NAME", nickname);
            }
        } else if (command == "AUTH" || (command == "NAME" && line != "NAME")) {
            registerClient(client, command, args);
        } else if (client.name.empty()) {
            client.queue("ERR NAME_REQUIRED");
        } else if (line == "CAPS FILES") {
            client.fileSupport = true;
            client.queue("OK CAPS FILES");
        } else if (line == "CAPS CHAT_ACTIONS") {
            client.chatActions = true;
            client.queue("OK CAPS CHAT_ACTIONS");
        } else if (line == "CAPS CHAT_ACTIONS2") {
            client.chatActions = true;
            client.chatActions2 = true;
            client.queue("OK CAPS CHAT_ACTIONS2");
        } else if (line == "CAPS CHAT_ACTIONS3") {
            client.chatActions3 = true;
            client.queue("OK CAPS CHAT_ACTIONS3");
        } else if (line == "CAPS FILES2") {
            client.fileSupport = true;
            client.extendedFiles = true;
            client.queue("OK CAPS FILES2");
        } else if (command == "FORWARD") {
            forwardMessage(client, args);
        } else if (command == "FORWARD_ROOM" && client.chatActions3) {
            forwardMessage(client, args, true);
        } else if (command == "PIN" || command == "UNPIN" || command == "REACT") {
            updateMessageDetails(client, command, args);
        } else if (line == "CAPS FILE_BATCH") {
            client.fileBatches = client.fileSupport && client.chatActions3;
            client.queue(client.fileBatches ? "OK CAPS FILE_BATCH" : "ERR UNKNOWN_COMMAND");
        } else if (command == "FILE") {
            handleFile(client, args);
        } else if (command == "SEND" || command == "SEND2" || command == "REPLY" || command == "SEND_TTL") {
            sendPrivate(client, command, args);
        } else if (command == "ACK" || command == "READ" || command == "EDIT" || command == "DELETE" || command == "READERS") {
            if (command == "READERS" && !client.chatActions3) {
                client.queue("ERR UNKNOWN_COMMAND");
                return;
            }
            changeMessage(client, command, args);
        } else if (command == "STATUS") {
            setPresence(client, args);
        } else if (command == "BLOCK" || command == "UNBLOCK") {
            setBlocked(client, args, command == "BLOCK");
        } else if (line == "BLOCKS") {
            for (const auto& peer : client.blockedUsers) {
                client.queue("BLOCKED " + peer);
            }
            client.queue("OK BLOCKS");
        } else if (command == "WHO" && protocol::isValidName(args)) {
            const auto* peer = findClient(args);
            client.queue("USER " + std::string(args) + " " + (peer == nullptr ? "offline" : peer->presence));
        } else if (command == "FIND") {
            search(client, args);
        } else if (command == "JOIN" || command == "LEAVE" || command == "POST" ||
            (client.chatActions3 && (command == "POST2" || command == "POST_TTL" || command == "MEMBERS"))) {
            group(client, command, args);
        } else if (client.chatActions3 && command == "CHAT_TTL") {
            configureTimer(client, args);
        } else if (client.chatActions3 && command == "POLL_CREATE") {
            createPoll(client, args);
        } else if (client.chatActions3 && command == "VOTE") {
            voteInPoll(client, args);
        } else if (client.chatActions3 && command == "POLL_VOTERS") {
            listPollVoters(client, args);
        } else if (command == "SETPROFILE_IMAGE") {
            profileImage(client, args);
        } else if (command == "PROFILE" || command == "PROFILE2" || command == "SETPROFILE") {
            profile(client, command, args);
        } else if (command == "HISTORY" || (client.chatActions3 && command == "HISTORY_DAY")) {
            history(client, args, command == "HISTORY_DAY");
        } else {
            client.queue("ERR UNKNOWN_COMMAND");
        }
    } catch (const StorageError& error) {
        std::clog << "Storage failure: " << error.what() << '\n' << std::flush;
        client.queue("ERR STORAGE");
    }
}

void Chat::leave(Client& client) {
    if (client.name.empty()) {
        return;
    }
    stopFileTransfers(client);
    for (const auto& room : client.rooms) {
        announceRoomPresence(client, room, false);
        if (std::none_of(clients.begin(), clients.end(), [&client, &room](const Client& peer) {
            return &peer != &client && peer.active() && peer.rooms.find(room) != peer.rooms.end();
        })) liveTimers.erase(conversationKey({}, room, true));
    }
    for (const auto& peer : clients) {
        if (!peer.name.empty()) liveTimers.erase(conversationKey(client.name, peer.name, false));
    }
    for (auto& entry : recent) {
        if (roomMessage(entry)) entry.roomAudience.erase(client.name);
    }
    // Volatile records are tied to both live sessions, even when one has an account.
    recent.erase(std::remove_if(recent.begin(), recent.end(), [&client](const Message& message) {
        return !roomMessage(message) && (message.sender == client.name || message.recipient == client.name);
    }), recent.end());
    std::clog << "Left: " << client.name << '\n' << std::flush;
}
