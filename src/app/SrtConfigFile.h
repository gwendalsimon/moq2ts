#pragma once

#include "media/SrtSource.h"

#include <QByteArray>
#include <QString>

#include <string>

namespace moq2ts {

// The SRT ingest of an --srt-config file (moqxr's srt.json format): its first
// srt_callers entry.
//   { "srt_callers": [{ "id": "...", "srt": { "mode": "listener", "host": "...",
//       "port": N, "latency_ms": N, "rcvbuf_bytes": N, "udp_rcvbuf_bytes": N,
//       "passphrase_file": "/abs/path", "pbkeylen": 16 } }] }
struct SrtConfigFile {
    QString id;
    SrtSource::Config srt;
};

// Parses an --srt-config file, reading the passphrase file it names. Empty on
// success; otherwise why the file cannot be used. No message names the
// passphrase or the passphrase file's path.
QString parseSrtConfigFile(const QByteArray& json, SrtConfigFile& out);

// Reads an SRT passphrase file into passphrase: the file holds the passphrase
// alone, 10 to 79 bytes (libsrt's limits), and one trailing LF or CRLF is
// dropped. path must be absolute. Outside Windows, a file that its group or
// others may read, write, or run is refused. Empty on success; otherwise why
// the file cannot be used.
QString readSrtPassphraseFile(const QString& path, std::string& passphrase);

} // namespace moq2ts
