// SRT encryption: a listener with a passphrase takes a caller with the same
// passphrase, and rejects one with another passphrase or none. For each caller,
// moq2ts logs "[SRT] caller <address> (@<id>)", and libsrt's own warning about
// a rejection names the same socket id. In caller mode, a rejected connection
// says why.
#include "media/SrtSource.h"

#include <srt/srt.h>

#include <QString>
#include <QtGlobal>

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstring>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <unistd.h>

using moq2ts::SrtSource;
using Clock = std::chrono::steady_clock;

namespace {

constexpr uint16_t kPort = 19874;
constexpr std::size_t kPkt = 188;
constexpr int kPayloadBytes = 5 * static_cast<int>(kPkt);
const std::string kKey = "listener-key-0123";

std::mutex g_logMutex;
std::vector<std::string> g_log;  // the SRT log lines (SrtSource::setLogSink), and moq2ts's Qt messages

void captureSrtLine(const std::string& line) {
    std::lock_guard<std::mutex> lock(g_logMutex);
    g_log.push_back(line.substr(0, line.find_last_not_of('\n') + 1));
}

void captureQt(QtMsgType, const QMessageLogContext&, const QString& message) {
    std::lock_guard<std::mutex> lock(g_logMutex);
    g_log.push_back(message.toStdString());
}


std::vector<std::string> logLines(const std::string& needle) {
    std::lock_guard<std::mutex> lock(g_logMutex);
    std::vector<std::string> out;
    for (const std::string& line : g_log) {
        if (line.find(needle) != std::string::npos) {
            out.push_back(line);
        }
    }
    return out;
}

bool anyLogLine(const std::string& needle) {
    return !logLines(needle).empty();
}

int countLines(const std::string& needle) {
    return static_cast<int>(logLines(needle).size());
}

// The sum of N over the "[srt] suppressed N <what> lines" summaries.
int suppressedCount(const std::string& what) {
    int total = 0;
    for (const std::string& line : logLines("[srt] suppressed ")) {
        if (line.find(" " + what + " lines") != std::string::npos) {
            total += std::stoi(line.substr(std::strlen("[srt] suppressed ")));
        }
    }
    return total;
}

bool expect(bool cond, const std::string& msg) {
    if (!cond) {
        std::cerr << "FAIL: " << msg << '\n';
    }
    return cond;
}

void onWatchdog(int) {
    static const char msg[] = "FAIL: srt encryption test timed out (is port 19874 busy?)\n";
    [[maybe_unused]] const ssize_t n = ::write(STDERR_FILENO, msg, sizeof(msg) - 1);
    ::_exit(2);
}

// A caller with the given passphrase (none when empty). Returns the connected
// socket, or SRT_INVALID_SOCK with rejectReason set.
SRTSOCKET call(const std::string& passphrase, int& rejectReason, SRTSOCKET& attempted) {
    SRTSOCKET sock = srt_create_socket();
    attempted = sock;
    int payload = kPayloadBytes;
    srt_setsockflag(sock, SRTO_PAYLOADSIZE, &payload, sizeof(payload));
    int timeoutMs = 3000;
    srt_setsockflag(sock, SRTO_CONNTIMEO, &timeoutMs, sizeof(timeoutMs));
    if (!passphrase.empty()) {
        srt_setsockflag(sock, SRTO_PASSPHRASE, passphrase.data(), static_cast<int>(passphrase.size()));
    }
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(kPort);
    ::inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
    rejectReason = SRT_REJ_UNKNOWN;
    if (srt_connect(sock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == SRT_ERROR) {
        rejectReason = srt_getrejectreason(sock);
        srt_close(sock);
        return SRT_INVALID_SOCK;
    }
    return sock;
}

bool readSome(int fd, std::size_t len, int timeoutMs) {
    std::size_t got = 0;
    const auto deadline = Clock::now() + std::chrono::milliseconds(timeoutMs);
    while (got < len) {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
        pollfd pfd{fd, POLLIN, 0};
        if (left <= 0 || ::poll(&pfd, 1, static_cast<int>(left)) <= 0) {
            return false;
        }
        char buf[4096];
        const ssize_t n = ::read(fd, buf, sizeof(buf));
        if (n <= 0) {
            return false;
        }
        got += static_cast<std::size_t>(n);
    }
    return true;
}

} // namespace

int main() {
    std::signal(SIGALRM, onWatchdog);
    ::alarm(40);
    qInstallMessageHandler(captureQt);
    SrtSource::setLogSink(captureSrtLine);

    SrtSource::Config cfg;
    cfg.host = "127.0.0.1";
    cfg.port = kPort;
    cfg.mode = SrtSource::Config::Mode::Listener;
    cfg.passphrase = kKey;
    cfg.pbKeyLen = 16;
    int listenSock = -1;
    const QString err = SrtSource::listen(cfg, listenSock);
    if (!expect(err.isEmpty(), "listen on 127.0.0.1:19874 failed (port busy?): " + err.toStdString())) {
        return 1;
    }

    int fds[2];
    if (!expect(::pipe(fds) == 0, "pipe")) {
        return 1;
    }
    std::atomic<bool> stop{false};
    std::thread loop([&] { SrtSource::listenLoop(listenSock, fds[1], stop); });
    bool ok = true;

    // The right passphrase: connected, and the data reaches the pipe.
    {
        int reason = 0;
        SRTSOCKET attempted = SRT_INVALID_SOCK;
        SRTSOCKET sock = call(kKey, reason, attempted);
        ok &= expect(sock != SRT_INVALID_SOCK, "right passphrase: the caller connects");
        if (sock != SRT_INVALID_SOCK) {
            std::vector<char> data(static_cast<std::size_t>(kPayloadBytes), static_cast<char>(0xAA));
            for (std::size_t i = 0; i < data.size(); i += kPkt) {
                data[i] = 0x47;
            }
            ok &= expect(srt_send(sock, data.data(), kPayloadBytes) != SRT_ERROR, "right passphrase: send");
            ok &= expect(readSome(fds[0], static_cast<std::size_t>(kPayloadBytes), 5000),
                         "right passphrase: the data reaches the pipe");
            srt_close(sock);
        }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(300));

    // A wrong passphrase, then none: rejected, each with its reason, and the
    // listener's lines pair the caller's address with libsrt's rejection.
    struct Case {
        const char* name;
        std::string passphrase;
        int reason;
        const char* libsrtReason;
    };
    for (const Case& c : {Case{"wrong passphrase", "another-key-4567", SRT_REJ_BADSECRET, "BADSECRET"},
                          Case{"no passphrase", std::string(), SRT_REJ_UNSECURE, "UNSECURE"}}) {
        // A second apart: each case's lines fit the 5-a-second budget.
        std::this_thread::sleep_for(std::chrono::milliseconds(1100));
        const std::size_t callersBefore = logLines("[SRT] caller 127.0.0.1:").size();
        int reason = 0;
        SRTSOCKET attempted = SRT_INVALID_SOCK;
        const SRTSOCKET sock = call(c.passphrase, reason, attempted);
        ok &= expect(sock == SRT_INVALID_SOCK, std::string(c.name) + ": the caller is refused");
        ok &= expect(reason == c.reason, std::string(c.name) + ": the caller's reject reason is " +
                                             srt_rejectreason_str(reason));
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        const std::vector<std::string> callers = logLines("[SRT] caller 127.0.0.1:");
        ok &= expect(callers.size() > callersBefore, std::string(c.name) + ": moq2ts logs the caller's address");
        if (callers.size() > callersBefore) {
            // "[SRT] caller 127.0.0.1:N (@ID)": libsrt's rejection names @ID.
            const std::string& line = callers[callersBefore];
            const std::size_t at = line.find("(@");
            const std::string id = at == std::string::npos ? std::string() : line.substr(at + 2, line.size() - at - 3);
            const std::vector<std::string> rejections = logLines("@" + id + ":newConnection: connection rejected");
            ok &= expect(!id.empty() && !rejections.empty() &&
                             rejections.front().find(c.libsrtReason) != std::string::npos,
                         std::string(c.name) + ": libsrt's rejection names socket @" + id + " and " + c.libsrtReason);
            std::cout << c.name << ":\n  " << line << "\n  "
                      << (rejections.empty() ? std::string("(no libsrt line)") : rejections.front()) << '\n';
        }
    }

    // Caller mode: a connection that the listener rejects says why.
    {
        SrtSource::Config callerCfg;
        callerCfg.host = "127.0.0.1";
        callerCfg.port = kPort;
        callerCfg.passphrase = "caller-key-89ab";
        int sock = -1;
        const QString callErr = SrtSource::connect(callerCfg, sock);
        ok &= expect(callErr.contains(QStringLiteral("rejected: ")) &&
                         callErr.contains(QString::fromLatin1(srt_rejectreason_str(SRT_REJ_BADSECRET))),
                     "caller mode: the error gives the reject reason: " + callErr.toStdString());
        ok &= expect(!callErr.contains(QStringLiteral("caller-key")), "caller mode: the error names no passphrase");
        std::cout << "caller mode: " << callErr.toStdString() << '\n';
    }
    // A passphrase that libsrt refuses (too short) fails at listen time.
    {
        SrtSource::Config shortKey = cfg;
        shortKey.port = kPort + 1;
        shortKey.passphrase = "short";
        int sock = -1;
        const QString shortErr = SrtSource::listen(shortKey, sock);
        ok &= expect(shortErr.contains(QStringLiteral("passphrase was refused")) &&
                         !shortErr.contains(QStringLiteral("short")),
                     "a 5-byte passphrase is refused: " + shortErr.toStdString());
        SrtSource::close(sock);
    }
    // A burst of 100 callers with a wrong passphrase: at most 5 caller lines
    // and 5 libsrt lines a second print, and the summaries account for every
    // caller line dropped.
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(1100));
        const int callersBefore = countLines("[SRT] caller ");
        const int libsrtBefore = countLines("/SRT:");
        const auto start = Clock::now();
        for (int i = 0; i < 100; ++i) {
            int reason = 0;
            SRTSOCKET attempted = SRT_INVALID_SOCK;
            call("another-key-4567", reason, attempted);
        }
        const double burstSeconds = std::chrono::duration<double>(Clock::now() - start).count();
        // The listen loop prints the last summary within a second and a poll.
        std::this_thread::sleep_for(std::chrono::milliseconds(1600));
        const int windows = static_cast<int>(burstSeconds) + 2;
        const int callers = countLines("[SRT] caller ") - callersBefore;
        const int libsrt = countLines("/SRT:") - libsrtBefore;
        ok &= expect(callers <= 5 * windows && libsrt <= 5 * windows,
                     "burst: " + std::to_string(callers) + " caller and " + std::to_string(libsrt) +
                         " libsrt lines in " + std::to_string(burstSeconds) + " s exceed 5 a second");
        ok &= expect(callers + suppressedCount("caller") == 100,
                     "burst: printed and suppressed caller lines make 100: " + std::to_string(callers) + " + " +
                         std::to_string(suppressedCount("caller")));
        ok &= expect(suppressedCount("libsrt") > 0, "burst: a libsrt summary line");
        std::cout << "burst of 100 callers in " << burstSeconds << " s: " << callers << " caller lines, " << libsrt
                  << " libsrt lines, suppressed " << suppressedCount("caller") << " caller and "
                  << suppressedCount("libsrt") << " libsrt lines\n";
    }
    // No line of the log names the listener's passphrase.
    ok &= expect(!anyLogLine(kKey), "no log line names the passphrase");

    stop.store(true, std::memory_order_release);
    loop.join();
    SrtSource::close(listenSock);
    ::close(fds[0]);
    ::close(fds[1]);
    SrtSource::shutdown();
    if (!ok) {
        return 1;
    }
    std::cout << "srt encryption tests passed\n";
    return 0;
}
