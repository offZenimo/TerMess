#include "chat.hpp"
#include "protocol.hpp"

#include <algorithm>
#include <iostream>
#include <limits>
#include <utility>

namespace {

constexpr std::size_t maxPendingBytes = 64 * 1024;
constexpr std::size_t maxRecentMessages = 1024;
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

void queueTimestamp(Client& client, const Message& message) {
    if (client.chatActions3 && message.sentAt > 0) {
        client.queue("SENT_AT " + std::to_string(message.id) + " " + std::to_string(message.sentAt));
    }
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
                       std::string_view forwardedFrom) {
    auto [recipient, body] = split(args);
    std::int64_t replyTo = 0;
    if (command == "REPLY") {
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
    if (command == "SEND" && !durable) {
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
    message.sentAt = unixSeconds();
    if (durable) {
        storage->insert(message);
    } else {
        message.id = nextGuestId--;
    }
    if (peer != nullptr && !peer->queue("MSG2 " + messageLine(message)) && !durable) {
        client.queue("ERR RECIPIENT_OFFLINE");
        return;
    }
    if (!durable) {
        if (recent.size() == maxRecentMessages) {
            recent.pop_front();
        }
        recent.push_back(message);
    }
    const auto id = std::to_string(message.id);
    if (client.chatActions && !message.forwardedFrom.empty()) {
        client.queue("FORWARDED " + id + " " + message.body);
    }
    client.queue("STATE " + id + " SENT");
    queueTimestamp(client, message);
    queueDetails(client, message);
    if (peer != nullptr && peer != &client && peer->active()) {
        queueTimestamp(*peer, message);
        queueDetails(*peer, message);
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

void Chat::forwardMessage(Client& client, std::string_view args) {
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
    sendPrivate(client, "SEND2", std::string(recipient) + " " + message.body,
        mode == "anonymous" ? protocol::anonymousForward : source);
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
        if (message.deleted || message.attachment || !hasContent(body) || !cleanText(body)) {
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

void Chat::group(Client& client, std::string_view command, std::string_view args) {
    const auto [room, content] = split(args);
    const bool modern = command == "POST2";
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
        if (modern) {
            const auto [parentId, text] = split(content);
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
        Message message{0, client.name, "#" + std::string(room), std::string(body), replyTo};
        message.sentAt = unixSeconds();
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
                    if (peer.queue(event)) message.roomAudience.insert(peer.name);
                } else if (&peer != &client) {
                    peer.queue(legacy);
                }
            }
        }
        if (!message.roomAudience.empty()) {
            if (recent.size() == maxRecentMessages) recent.pop_front();
            recent.push_back(std::move(message));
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
            event = "DELETED " + id;
        } else if (command == "EDIT" && !message.attachment && hasContent(value) && cleanText(value)) {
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
    const auto notify = [&](Client& peer) {
        if (!peer.active() || !peer.chatActions3) return;
        if (message.id == 0) message.id = nextGuestId--;
        if (peer.queue("FILE_MESSAGE " + std::to_string(upload.id) + " " + std::to_string(message.id) +
            " " + std::to_string(message.sentAt)) && !upload.room.empty()) {
            message.roomAudience.insert(peer.name);
        }
    };
    notify(sender);
    for (const int fd : upload.recipients) {
        if (auto* peer = fileRecipient(fd); peer != nullptr && peer != &sender) notify(*peer);
    }
    if (message.id != 0) {
        if (recent.size() == maxRecentMessages) recent.pop_front();
        recent.push_back(std::move(message));
    }
}

void Chat::profile(Client& client, std::string_view command, std::string_view args) {
    if (storage == nullptr) {
        client.queue("ERR AUTH_UNAVAILABLE");
        return;
    }
    if (command == "PROFILE") {
        const auto record = storage->profile(args.empty() ? std::string_view(client.name) : args);
        if (record.username.empty()) {
            client.queue("ERR USER_NOT_FOUND");
            return;
        }
        client.queue("PROFILE " + record.username + "\t" + record.displayName + "\t" + record.bio + "\t" + record.avatar);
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
    } else {
        client.queue("ERR INVALID_PROFILE");
        return;
    }
    storage->updateProfile(record);
    client.queue("OK SETPROFILE");
}

void Chat::history(Client& client, std::string_view peer) {
    if (!client.authenticated) {
        client.queue("ERR AUTH_REQUIRED");
        return;
    }
    if (!protocol::isValidName(peer)) {
        client.queue("ERR USAGE_HISTORY");
        return;
    }
    for (const auto& message : storage->history(client.name, peer, client.chatActions)) {
        client.queue("HISTORY " + std::to_string(message.id) + " " + message.sender + " " + message.recipient +
                     " " + std::to_string(message.replyTo) + " " + statusName(message.status) +
                     (message.deleted ? " DELETED" : " BODY " + message.body));
        queueTimestamp(client, message);
        queueDetails(client, message);
    }
    client.queue("OK HISTORY");
}

void Chat::handle(Client& client, std::string_view line) {
    const auto [command, args] = split(line);
    try {
        if (line == "QUIT") {
            client.queue("BYE");
            client.closeAfterWrite = true;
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
        } else if (command == "PIN" || command == "UNPIN" || command == "REACT") {
            updateMessageDetails(client, command, args);
        } else if (command == "FILE") {
            handleFile(client, args);
        } else if (command == "SEND" || command == "SEND2" || command == "REPLY") {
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
            (client.chatActions3 && (command == "POST2" || command == "MEMBERS"))) {
            group(client, command, args);
        } else if (command == "PROFILE" || command == "SETPROFILE") {
            profile(client, command, args);
        } else if (command == "HISTORY") {
            history(client, args);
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
