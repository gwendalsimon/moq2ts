#include "SrtConfigFile.h"

#include <QDir>
#include <QFile>
#include <QFileDevice>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>

namespace moq2ts {

QString readSrtPassphraseFile(const QString& path, std::string& passphrase) {
    passphrase.clear();
    if (!QDir::isAbsolutePath(path)) {
        return QStringLiteral("passphrase_file must be an absolute path");
    }
    QFile file(path);
    if (!file.exists()) {
        return QStringLiteral("passphrase_file does not exist");
    }
#ifndef Q_OS_WIN
    // A systemd credential (LoadCredential) is 0400 and passes; a key that the
    // file's group or others can reach is not kept secret.
    constexpr QFileDevice::Permissions kGroupOrOther =
        QFileDevice::ReadGroup | QFileDevice::WriteGroup | QFileDevice::ExeGroup | QFileDevice::ReadOther |
        QFileDevice::WriteOther | QFileDevice::ExeOther;
    if (file.permissions() & kGroupOrOther) {
        return QStringLiteral("passphrase_file must not be accessible to its group or others "
                              "(chmod 600 or 400)");
    }
#endif
    if (!file.open(QIODevice::ReadOnly)) {
        return QStringLiteral("passphrase_file cannot be read: %1").arg(file.errorString());
    }
    // One byte more than the longest passphrase plus CRLF tells "too long".
    QByteArray bytes = file.read(82);
    file.close();
    if (bytes.endsWith("\r\n")) {
        bytes.chop(2);
    } else if (bytes.endsWith('\n')) {
        bytes.chop(1);
    }
    if (bytes.size() < 10 || bytes.size() > 79) {
        return QStringLiteral("the passphrase in passphrase_file must be 10 to 79 bytes long");
    }
    passphrase.assign(bytes.constData(), static_cast<std::size_t>(bytes.size()));
    return {};
}

QString parseSrtConfigFile(const QByteArray& json, SrtConfigFile& out) {
    const QJsonDocument doc = QJsonDocument::fromJson(json);
    if (!doc.isObject()) {
        return QStringLiteral("SRT config is not valid JSON");
    }
    const QJsonArray callers = doc.object().value(QStringLiteral("srt_callers")).toArray();
    if (callers.isEmpty()) {
        return QStringLiteral("SRT config has no srt_callers entries");
    }
    const QJsonObject caller = callers[0].toObject();
    const QJsonObject srtObj = caller.value(QStringLiteral("srt")).toObject();
    out.id = caller.value(QStringLiteral("id")).toString(QStringLiteral("default"));

    SrtSource::Config& cfg = out.srt;
    const QString modeStr = srtObj.value(QStringLiteral("mode")).toString(QStringLiteral("caller"));
    if (modeStr != QStringLiteral("caller") && modeStr != QStringLiteral("listener")) {
        return QStringLiteral("SRT config: unknown mode '%1' (use \"caller\" or \"listener\")").arg(modeStr);
    }
    const bool listener = modeStr == QStringLiteral("listener");
    cfg.mode = listener ? SrtSource::Config::Mode::Listener : SrtSource::Config::Mode::Caller;
    // A listener binds host; by default every interface.
    cfg.host = srtObj.value(QStringLiteral("host"))
                   .toString(listener ? QStringLiteral("0.0.0.0") : QStringLiteral("127.0.0.1"))
                   .toStdString();
    cfg.port = static_cast<uint16_t>(srtObj.value(QStringLiteral("port")).toInt(9000));
    cfg.latencyMs = srtObj.value(QStringLiteral("latency_ms")).toInt(120);
    // Optional receive-headroom overrides; absent keys keep the built-in defaults.
    cfg.rcvBufBytes = srtObj.value(QStringLiteral("rcvbuf_bytes")).toInt(cfg.rcvBufBytes);
    cfg.udpRcvBufBytes = srtObj.value(QStringLiteral("udp_rcvbuf_bytes")).toInt(cfg.udpRcvBufBytes);

    // Encryption: a passphrase read from a file, never from the config itself.
    const QJsonValue pbKeyLen = srtObj.value(QStringLiteral("pbkeylen"));
    if (!pbKeyLen.isUndefined()) {
        const int len = pbKeyLen.toInt(-1);
        if (!pbKeyLen.isDouble() || (len != 0 && len != 16 && len != 24 && len != 32)) {
            return QStringLiteral("SRT config: pbkeylen must be 0, 16, 24, or 32");
        }
        cfg.pbKeyLen = len;
    }
    const QJsonValue passphraseFile = srtObj.value(QStringLiteral("passphrase_file"));
    if (passphraseFile.isUndefined()) {
        if (cfg.pbKeyLen != 0) {
            return QStringLiteral("SRT config: pbkeylen needs passphrase_file");
        }
        return {};
    }
    if (!passphraseFile.isString()) {
        return QStringLiteral("SRT config: passphrase_file must be a string");
    }
    const QString error = readSrtPassphraseFile(passphraseFile.toString(), cfg.passphrase);
    return error.isEmpty() ? QString() : QStringLiteral("SRT config: %1").arg(error);
}

} // namespace moq2ts
