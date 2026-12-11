// --srt-config: what the srt.json keys give, and the checks on the passphrase
// file (absolute path, length, and, outside Windows, its permissions).
#include "app/SrtConfigFile.h"

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>

#include <iostream>
#include <string>

using moq2ts::SrtConfigFile;
using moq2ts::SrtSource;

namespace {

bool expect(bool cond, const std::string& msg) {
    if (!cond) {
        std::cerr << "FAIL: " << msg << "\n";
    }
    return cond;
}

// Writes bytes to dir/name with the given permissions; returns its path.
QString writeKey(const QTemporaryDir& dir, const QString& name, const QByteArray& bytes,
                 QFileDevice::Permissions perms) {
    const QString path = dir.filePath(name);
    QFile file(path);
    file.open(QIODevice::WriteOnly | QIODevice::Truncate);
    file.write(bytes);
    file.close();
    QFile::setPermissions(path, perms);
    return path;
}

QByteArray config(const QString& srtKeys) {
    return QStringLiteral("{ \"srt_callers\": [{ \"id\": \"enc\", \"srt\": { \"mode\": \"listener\", "
                          "\"host\": \"127.0.0.1\", \"port\": 9310, \"latency_ms\": 400%1 } }] }")
        .arg(srtKeys)
        .toUtf8();
}

QByteArray jsonString(const QString& path) {
    return QStringLiteral("\"%1\"").arg(path).toUtf8();
}

} // namespace

int main() {
    bool ok = true;
    QTemporaryDir dir;
    ok &= expect(dir.isValid(), "temporary directory");
    const auto owner = QFileDevice::ReadOwner | QFileDevice::WriteOwner;
    const auto ownerReadOnly = QFileDevice::ReadOwner;  // 0400, as systemd's LoadCredential
    const auto worldReadable = owner | QFileDevice::ReadGroup | QFileDevice::ReadOther;  // 0644

    // The keys moq2ts always read, unchanged; no encryption without the key.
    {
        SrtConfigFile out;
        const QString err = moq2ts::parseSrtConfigFile(config(QString()), out);
        ok &= expect(err.isEmpty(), "plain config: " + err.toStdString());
        ok &= expect(out.id == QStringLiteral("enc") && out.srt.mode == SrtSource::Config::Mode::Listener &&
                         out.srt.host == "127.0.0.1" && out.srt.port == 9310 && out.srt.latencyMs == 400,
                     "plain config: id, mode, host, port, latency");
        ok &= expect(out.srt.passphrase.empty() && out.srt.pbKeyLen == 0, "plain config: no encryption");
    }
    // A caller by default, and a listener on every interface by default.
    {
        SrtConfigFile out;
        moq2ts::parseSrtConfigFile("{ \"srt_callers\": [{ \"srt\": { \"port\": 9 } }] }", out);
        ok &= expect(out.id == QStringLiteral("default") && out.srt.mode == SrtSource::Config::Mode::Caller &&
                         out.srt.host == "127.0.0.1" && out.srt.latencyMs == 120,
                     "defaults: caller to 127.0.0.1, latency 120");
        SrtConfigFile listener;
        moq2ts::parseSrtConfigFile("{ \"srt_callers\": [{ \"srt\": { \"mode\": \"listener\" } }] }", listener);
        ok &= expect(listener.srt.host == "0.0.0.0" && listener.srt.port == 9000, "defaults: listener on 0.0.0.0:9000");
    }
    // Malformed files.
    {
        SrtConfigFile out;
        ok &= expect(!moq2ts::parseSrtConfigFile("not json", out).isEmpty(), "invalid JSON is refused");
        ok &= expect(!moq2ts::parseSrtConfigFile("{ \"srt_callers\": [] }", out).isEmpty(), "no caller is refused");
        ok &= expect(!moq2ts::parseSrtConfigFile("{ \"srt_callers\": [{ \"srt\": { \"mode\": \"rendezvous\" } }] }", out)
                          .isEmpty(),
                     "an unknown mode is refused");
    }

    // A 0400 key file (systemd's LoadCredential) with a trailing newline:
    // read, the newline dropped, pbkeylen kept.
    const QByteArray key = "correct-horse-battery";
    {
        const QString path = writeKey(dir, QStringLiteral("srt-pass"), key + "\n", ownerReadOnly);
        SrtConfigFile out;
        const QString err = moq2ts::parseSrtConfigFile(
            config(QStringLiteral(", \"passphrase_file\": %1, \"pbkeylen\": 32").arg(QString::fromUtf8(jsonString(path)))),
            out);
        ok &= expect(err.isEmpty(), "0400 key file: " + err.toStdString());
        ok &= expect(out.srt.passphrase == key.toStdString() && out.srt.pbKeyLen == 32,
                     "0400 key file: passphrase without its newline, pbkeylen 32");
    }
    // 0600 with CRLF; pbkeylen absent stays 0 (libsrt chooses).
    {
        const QString path = writeKey(dir, QStringLiteral("crlf"), key + "\r\n", owner);
        std::string passphrase;
        ok &= expect(moq2ts::readSrtPassphraseFile(path, passphrase).isEmpty() && passphrase == key.toStdString(),
                     "0600 key file: CRLF dropped");
    }
#ifndef Q_OS_WIN
    // A key its group or others can reach is refused, and the message names
    // neither the passphrase nor the path.
    {
        const QString path = writeKey(dir, QStringLiteral("open"), key, worldReadable);
        std::string passphrase;
        const QString err = moq2ts::readSrtPassphraseFile(path, passphrase);
        ok &= expect(err.contains(QStringLiteral("group or others")) && passphrase.empty(),
                     "0644 key file is refused: " + err.toStdString());
        ok &= expect(!err.contains(QString::fromUtf8(key)) && !err.contains(path), "the refusal names no secret or path");
        const QString groupOnly = writeKey(dir, QStringLiteral("group"), key, owner | QFileDevice::ReadGroup);
        ok &= expect(!moq2ts::readSrtPassphraseFile(groupOnly, passphrase).isEmpty(), "0640 key file is refused");
        const QString otherWrite = writeKey(dir, QStringLiteral("ow"), key, owner | QFileDevice::WriteOther);
        ok &= expect(!moq2ts::readSrtPassphraseFile(otherWrite, passphrase).isEmpty(), "0602 key file is refused");
    }
#endif
    // Length: 10 and 79 bytes pass; 9 and 80 do not. A newline does not count.
    {
        std::string passphrase;
        ok &= expect(moq2ts::readSrtPassphraseFile(writeKey(dir, QStringLiteral("l10"), QByteArray(10, 'k') + "\n", owner),
                                                   passphrase)
                             .isEmpty() &&
                         passphrase.size() == 10,
                     "a 10-byte passphrase passes");
        ok &= expect(moq2ts::readSrtPassphraseFile(writeKey(dir, QStringLiteral("l79"), QByteArray(79, 'k'), owner),
                                                   passphrase)
                         .isEmpty(),
                     "a 79-byte passphrase passes");
        ok &= expect(!moq2ts::readSrtPassphraseFile(writeKey(dir, QStringLiteral("l9"), QByteArray(9, 'k'), owner),
                                                    passphrase)
                          .isEmpty(),
                     "a 9-byte passphrase is refused");
        ok &= expect(!moq2ts::readSrtPassphraseFile(writeKey(dir, QStringLiteral("l80"), QByteArray(80, 'k'), owner),
                                                    passphrase)
                          .isEmpty(),
                     "an 80-byte passphrase is refused");
        ok &= expect(!moq2ts::readSrtPassphraseFile(writeKey(dir, QStringLiteral("empty"), QByteArray(), owner),
                                                    passphrase)
                          .isEmpty(),
                     "an empty file is refused");
    }
    // Path and file errors, and the pbkeylen rules.
    {
        std::string passphrase;
        ok &= expect(!moq2ts::readSrtPassphraseFile(QStringLiteral("srt-pass"), passphrase).isEmpty(),
                     "a relative path is refused");
        ok &= expect(!moq2ts::readSrtPassphraseFile(dir.filePath(QStringLiteral("missing")), passphrase).isEmpty(),
                     "a missing file is refused");
        SrtConfigFile out;
        ok &= expect(!moq2ts::parseSrtConfigFile(config(QStringLiteral(", \"pbkeylen\": 16")), out).isEmpty(),
                     "pbkeylen without passphrase_file is refused");
        const QString path = writeKey(dir, QStringLiteral("k"), key, owner);
        const QString file = QString::fromUtf8(jsonString(path));
        for (const char* bad : {"20", "-1", "\"16\"", "true"}) {
            ok &= expect(!moq2ts::parseSrtConfigFile(
                              config(QStringLiteral(", \"passphrase_file\": %1, \"pbkeylen\": %2").arg(file, QLatin1String(bad))),
                              out)
                              .isEmpty(),
                         std::string("pbkeylen ") + bad + " is refused");
        }
        for (int good : {0, 16, 24, 32}) {
            ok &= expect(moq2ts::parseSrtConfigFile(
                             config(QStringLiteral(", \"passphrase_file\": %1, \"pbkeylen\": %2").arg(file).arg(good)), out)
                                 .isEmpty() &&
                             out.srt.pbKeyLen == good,
                         "pbkeylen " + std::to_string(good) + " is taken");
        }
        ok &= expect(!moq2ts::parseSrtConfigFile(config(QStringLiteral(", \"passphrase_file\": 5")), out).isEmpty(),
                     "a passphrase_file that is not a string is refused");
    }

    if (!ok) {
        return 1;
    }
    std::cout << "srt config file tests passed\n";
    return 0;
}
