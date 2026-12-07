#include "chat.hpp"
#include "protocol.hpp"

#include <algorithm>
#include <limits>
#include <utility>

namespace {

constexpr auto fileTimeout = std::chrono::seconds(30);

std::string_view takeField(std::string_view& line) {
    const auto space = line.find(' ');
    if (space == std::string_view::npos) {
        return std::exchange(line, {});
    }
    const auto token = line.substr(0, space);
    line.remove_prefix(space + 1);
    return token;
}

std::size_t base64Size(std::string_view value) {
    if (value.empty() || value.size() % 4 != 0) {
        return 0;
    }
    const auto payload = value.find_last_not_of('=') + 1;
    const auto padding = value.size() - payload;
    if (padding > 2 || value.substr(0, payload).find_first_not_of(
            "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/") != std::string_view::npos) {
        return 0;
    }
    return value.size() / 4 * 3 - padding;
}

}  // namespace

Client* Chat::fileRecipient(int fd) {
    const auto peer = std::find_if(clients.begin(), clients.end(),
        [fd](const Client& client) { return client.fd == fd; });
    return peer == clients.end() ? nullptr : &*peer;
}

bool Chat::relayFile(const FileUpload& upload, std::string_view frame) {
    for (const int fd : upload.recipients) {
        const auto* peer = fileRecipient(fd);
        if (peer == nullptr || !peer->active() || !peer->canQueue(frame)) {
            return false;
        }
    }
    for (const int fd : upload.recipients) {
        fileRecipient(fd)->queue(frame);
    }
    return true;
}

void Chat::beginFile(Client& client, std::string_view args, bool grouped) {
    if (client.upload) {
        client.queue("ERR FILE_ALREADY_SENDING");
        return;
    }
    const auto kind = takeField(args);
    const auto target = takeField(args);
    const auto size = takeField(args);
    const auto name = takeField(args);
    std::uint64_t group = 0;
    if (grouped && !options::parseInteger(takeField(args), group, std::uint64_t{1},
                                        std::numeric_limits<std::uint64_t>::max())) {
        client.queue("ERR FILE_INVALID");
        return;
    }
    const auto caption = args;
    const auto nameLength = base64Size(name);
    const auto captionLength = base64Size(caption);
    std::size_t bytes = 0;
    const auto limit = client.extendedFiles ? protocol::maxExtendedFileBytes : protocol::maxFileBytes;
    if ((kind != "USER" && kind != "ROOM") || !protocol::isValidName(target) ||
        !options::parseInteger(size, bytes, std::size_t{0}, limit) ||
        nameLength == 0 || nameLength > protocol::maxFileNameBytes ||
        (!caption.empty() && (!client.extendedFiles || captionLength == 0 ||
                              captionLength > protocol::maxFileCaptionBytes))) {
        client.queue("ERR FILE_INVALID");
        return;
    }

    FileUpload upload{nextFileId, bytes, {}, {}, std::chrono::steady_clock::now() + fileTimeout};
    upload.target = target;
    upload.group = group;
    if (kind == "ROOM") {
        if (client.rooms.find(target) == client.rooms.end()) {
            client.queue("ERR FILE_NOT_IN_ROOM");
            return;
        }
        upload.room = target;
        for (const auto& peer : clients) {
            if (&peer != &client && peer.active() && peer.fileSupport && peer.rooms.find(target) != peer.rooms.end()) {
                upload.recipients.push_back(peer.fd);
            }
        }
    } else {
        const auto* peer = findClient(target);
        if (client.blockedUsers.find(target) != client.blockedUsers.end() ||
            blocksSender(peer, target, client.name)) {
            client.queue("ERR FILE_NO_RECIPIENT");
            return;
        }
        if (peer != nullptr && !peer->fileSupport) {
            client.queue("ERR FILE_UNSUPPORTED");
            return;
        }
        if (peer != nullptr) {
            upload.recipients.push_back(peer->fd);
        }
    }
    if (upload.recipients.empty()) {
        client.queue("ERR FILE_NO_RECIPIENT");
        return;
    }
    for (const int fd : upload.recipients) {
        const auto* peer = fileRecipient(fd);
        if (!peer->extendedFiles && (bytes > protocol::maxFileBytes || !caption.empty())) {
            client.queue("ERR FILE_RECIPIENT_LIMIT");
            return;
        }
        if (peer->incomingFiles >= protocol::maxIncomingFiles) {
            client.queue("ERR FILE_BUSY");
            return;
        }
    }

    const auto id = std::to_string(nextFileId++);
    const auto room = upload.room.empty() ? "-" : upload.room;
    auto start = "FILE START " + id + " " + client.name + " " + room + " " +
        std::to_string(bytes) + " " + std::string(name);
    if (!caption.empty()) {
        start += ' ';
        start += caption;
    }
    if (!relayFile(upload, start)) {
        client.queue("ERR FILE_BUSY");
        return;
    }
    for (const int fd : upload.recipients) {
        ++fileRecipient(fd)->incomingFiles;
    }
    client.upload = std::move(upload);
    client.queue("OK FILE BEGIN " + id);
}

void Chat::handleFile(Client& client, std::string_view args) {
    if (!client.fileSupport) {
        client.queue("ERR FILE_UNSUPPORTED");
        return;
    }
    const auto action = takeField(args);
    if (action == "BEGIN" || (action == "BEGIN_GROUP" && client.fileBatches)) {
        beginFile(client, args, action == "BEGIN_GROUP");
        return;
    }
    const auto id = takeField(args);
    std::uint64_t fileId = 0;
    if (!options::parseInteger(id, fileId, std::uint64_t{1}, std::numeric_limits<std::uint64_t>::max())) {
        client.queue("ERR FILE_INVALID");
        return;
    }
    const auto transferId = std::to_string(fileId);
    if (!client.upload || fileId != client.upload->id) {
        client.queue("ERR FILE_UNKNOWN " + transferId);
        return;
    }

    auto& upload = *client.upload;
    const auto bytes = base64Size(args);
    if (action == "DATA" && bytes != 0 && bytes <= protocol::maxFileChunkBytes && bytes <= upload.remaining) {
        if (!relayFile(upload, "FILE DATA " + transferId + " " + std::string(args))) {
            releaseFile(client, true);
            client.queue("ERR FILE_BUSY " + transferId);
            return;
        }
        upload.remaining -= bytes;
        upload.deadline = std::chrono::steady_clock::now() + fileTimeout;
        client.queue("OK FILE DATA " + transferId);
        return;
    }
    if (action == "END" && args.empty() && upload.remaining == 0) {
        if (!relayFile(upload, "FILE END " + transferId)) {
            releaseFile(client, true);
            client.queue("ERR FILE_BUSY " + transferId);
            return;
        }
        client.queue("OK FILE END " + transferId);
        announceFileMessage(client, upload);
        releaseFile(client, false);
        return;
    }
    releaseFile(client, true);
    if (action == "CANCEL" && args.empty()) {
        client.queue("OK FILE CANCEL " + transferId);
    } else {
        client.queue("ERR FILE_INVALID " + transferId);
    }
}

void Chat::releaseFile(Client& sender, bool cancelled) {
    auto upload = std::exchange(sender.upload, std::nullopt);
    const auto cancel = "FILE CANCEL " + std::to_string(upload->id);
    for (const int fd : upload->recipients) {
        if (auto* peer = fileRecipient(fd)) {
            --peer->incomingFiles;
            if (cancelled && peer->active() && peer->canQueue(cancel)) {
                peer->queue(cancel);
            }
        }
    }
}

void Chat::stopFileTransfers(const Client& client, std::optional<std::string_view> room) {
    for (auto& sender : clients) {
        if (!sender.upload || (room && sender.upload->room != *room)) {
            continue;
        }
        const auto& recipients = sender.upload->recipients;
        if (&sender != &client && std::find(recipients.begin(), recipients.end(), client.fd) == recipients.end()) {
            continue;
        }
        const auto error = "ERR FILE_PEER_LOST " + std::to_string(sender.upload->id);
        releaseFile(sender, true);
        if (sender.active() && (&sender != &client || room) && sender.canQueue(error)) {
            sender.queue(error);
        }
    }
}

bool Chat::hasFileUploads() const {
    return std::any_of(clients.begin(), clients.end(), [](const Client& client) { return client.upload.has_value(); });
}

void Chat::expireFileUploads() {
    const auto now = std::chrono::steady_clock::now();
    for (auto& client : clients) {
        if (client.upload && client.upload->deadline <= now) {
            const auto error = "ERR FILE_TIMEOUT " + std::to_string(client.upload->id);
            releaseFile(client, true);
            if (client.active() && client.canQueue(error)) {
                client.queue(error);
            }
        }
    }
}
