#include "chat_window.hpp"

#include "conversation_widgets.hpp"

#include <QBuffer>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QImageReader>
#include <QLineEdit>
#include <QNetworkReply>
#include <QPushButton>
#include <algorithm>

namespace {

QUrl avatarUrl(const QString& value) {
    const QUrl url(value, QUrl::StrictMode);
    return url.isValid() && url.scheme() == QStringLiteral("https") &&
        !url.host().isEmpty() && url.userInfo().isEmpty() ? url : QUrl{};
}

bool validProfileText(const QByteArray& text, int limit) {
    return text.size() <= limit && std::none_of(text.cbegin(), text.cend(),
        [](unsigned char ch) { return ch < 32 || ch == 127; });
}

}  // namespace

QString ChatWindow::displayName(const QString& nickname) const {
    const auto profile = profiles_.constFind(nickname);
    return profile == profiles_.cend() || profile->name.isEmpty() ? nickname : profile->name;
}

QPixmap ChatWindow::avatarPhoto(const QString& nickname) const {
    const auto profile = profiles_.constFind(nickname);
    return profile == profiles_.cend() ? QPixmap{} : profile->photo;
}

void ChatWindow::showProfile(const QString& nickname) {
    if (!signedIn_) return;
    if (account_ && pending_.command == Command::none &&
        request("PROFILE " + nickname.toLatin1(), {Command::profileRead, nickname, QStringLiteral("open")})) return;
    openProfileEditor(nickname);
}

void ChatWindow::openProfileEditor(const QString& nickname) {
    const bool own = nickname == self_;
    const bool editable = own && account_ && profiles_.contains(nickname);
    const auto profile = profiles_.value(nickname);
    QDialog dialog(this);
    dialog.setWindowTitle(own ? tr("My profile") : tr("Profile"));
    dialog.setObjectName(QStringLiteral("profileEditor"));
    auto* layout = new QFormLayout(&dialog);
    auto* picture = new QLabel;
    picture->setPixmap(conversationAvatar(displayName(nickname), 72, devicePixelRatioF(), profile.photo));
    layout->addRow(picture);
    auto* username = new QLineEdit(QStringLiteral("@") + nickname);
    username->setReadOnly(true);
    layout->addRow(tr("Username"), username);
    auto* name = new QLineEdit(profile.name);
    name->setObjectName(QStringLiteral("profileDisplayName"));
    name->setReadOnly(!editable);
    name->setMaxLength(64);
    layout->addRow(tr("Display name"), name);
    auto* bio = new QLineEdit(profile.bio);
    bio->setObjectName(QStringLiteral("profileBio"));
    bio->setReadOnly(!editable);
    bio->setMaxLength(240);
    layout->addRow(tr("Bio"), bio);
    auto* avatar = new QLineEdit(profile.avatar.toString());
    avatar->setObjectName(QStringLiteral("profileAvatarUrl"));
    avatar->setReadOnly(!editable);
    avatar->setMaxLength(240);
    avatar->setPlaceholderText(QStringLiteral("https://"));
    layout->addRow(tr("Avatar URL"), avatar);
    auto* notice = new QLabel;
    notice->setWordWrap(true);
    notice->setTextFormat(Qt::PlainText);
    if (!editable && own)
        notice->setText(account_ ? tr("Profile data is unavailable.") : tr("Sign in with a device key to edit your profile."));
    layout->addRow(notice);
    auto* buttons = new QDialogButtonBox(editable ? QDialogButtonBox::Save | QDialogButtonBox::Cancel
                                                 : QDialogButtonBox::Close);
    layout->addRow(buttons);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, [&, this] {
        const auto display = name->text().trimmed().toUtf8();
        const auto description = bio->text().trimmed().toUtf8();
        const auto url = avatar->text().trimmed();
        const auto photo = avatarUrl(url).toEncoded();
        if (!validProfileText(display, 64) || !validProfileText(description, 240) || photo.size() > 240 ||
            (!url.isEmpty() && photo.isEmpty())) {
            notice->setText(tr("Use an HTTPS avatar URL and shorten the name, bio, or link."));
            return;
        }
        if (!signedIn_ || pending_.command != Command::none) {
            notice->setText(tr("Wait for the current request and try again."));
            return;
        }
        if (display != profile.name.toUtf8()) profileUpdates_.append({"display", display});
        if (description != profile.bio.toUtf8()) profileUpdates_.append({"bio", description});
        if (photo != profile.avatar.toEncoded()) profileUpdates_.append({"avatar", photo});
        if (!profileUpdates_.isEmpty() && !sendProfileUpdate()) {
            profileUpdates_.clear();
            notice->setText(tr("Could not save your profile."));
            return;
        }
        dialog.accept();
    });
    dialog.resize(475, dialog.sizeHint().height());
    dialog.exec();
}

bool ChatWindow::sendProfileUpdate() {
    if (profileUpdates_.isEmpty()) return false;
    const auto [field, value] = profileUpdates_.takeFirst();
    return request("SETPROFILE " + field + ' ' + value, {Command::profileSave, self_});
}

void ChatWindow::receiveProfile(const QByteArray& fields) {
    const auto parts = fields.split('\t');
    if (parts.size() != 4 || QString::fromLatin1(parts.first()) != pending_.chat) return;
    const auto nickname = pending_.chat;
    const auto action = pending_.body;
    auto& profile = profiles_[nickname];
    profile.name = QString::fromUtf8(parts.at(1));
    profile.bio = QString::fromUtf8(parts.at(2));
    const auto url = avatarUrl(QString::fromUtf8(parts.at(3)));
    if (url != profile.avatar) {
        profile.avatar = url;
        profile.photo = {};
        if (url.isValid() && !url.isEmpty()) loadAvatar(nickname);
    }
    updateProfileWidgets();
    finishRequest();
    if (action == QStringLiteral("saved")) feedback_->setText(tr("Profile saved."));
    if (action == QStringLiteral("open"))
        QTimer::singleShot(0, this, [this, nickname] { if (signedIn_) openProfileEditor(nickname); });
}

void ChatWindow::loadAvatar(const QString& nickname) {
    const auto url = profiles_.value(nickname).avatar;
    QNetworkRequest request(url);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    request.setAttribute(QNetworkRequest::AuthenticationReuseAttribute, QNetworkRequest::Manual);
    request.setTransferTimeout(6000);
    auto* reply = avatarNetwork_.get(request);
    constexpr qint64 limit = 1024 * 1024;
    reply->setReadBufferSize(limit + 1);
    connect(reply, &QNetworkReply::readyRead, reply, [reply] {
        if (reply->bytesAvailable() > limit) reply->abort();
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply, nickname, url, session = profileSession_] {
        reply->deleteLater();
        if (session != profileSession_ || reply->error() != QNetworkReply::NoError ||
            reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() != 200 ||
            reply->bytesAvailable() > limit || profiles_.value(nickname).avatar != url) return;
        auto bytes = reply->readAll();
        QBuffer source(&bytes);
        source.open(QIODevice::ReadOnly);
        QImageReader reader(&source);
        const auto size = reader.size();
        if (!size.isValid() || size.width() > 4096 || size.height() > 4096) return;
        reader.setAutoTransform(true);
        reader.setScaledSize(size.scaled(192, 192, Qt::KeepAspectRatio));
        const auto image = reader.read();
        if (image.isNull()) return;
        profiles_[nickname].photo = QPixmap::fromImage(image);
        updateProfileWidgets();
    });
}

void ChatWindow::updateProfileWidgets() {
    ownProfile_->setText(displayName(self_));
    ownProfile_->setIcon(QIcon(conversationAvatar(displayName(self_), 40, devicePixelRatioF(), avatarPhoto(self_))));
    for (auto& chat : chats_) updateEntry(chat);
    filterChats();
    refreshControls();
    if (!activeChat_.isEmpty()) renderChat();
}
