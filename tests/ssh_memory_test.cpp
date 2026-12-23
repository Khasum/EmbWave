// Test-only GNU ld wrappers reroute the real libssh2 session through its
// allocator callbacks. No process-wide allocator replacement or production
// instrumentation. Exactly one SSH worker is active at any time.
#include "ssh_transport.h"
#include "ssh_ui_helpers.h"

#include <libssh2.h>
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QThread>
#include <windows.h>
#include <psapi.h>
#include <algorithm>
#include <QEventLoop>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <memory>

using namespace monitor;

namespace {
struct alignas(std::max_align_t) Header { size_t bytes; };
struct Totals {
    size_t live = 0, blocks = 0, peak = 0;
    int opened = 0, freed = 0, lastResult = 0;
} stats;

void *resize(void *memory, size_t count) {
    if (count > std::numeric_limits<size_t>::max() - sizeof(Header)) return nullptr;
    auto *h = memory ? static_cast<Header *>(memory) - 1 : nullptr;
    const bool fresh = !h;
    const size_t old = h ? h->bytes : 0;
    auto *next = static_cast<Header *>(std::realloc(h, sizeof(Header) + count));
    if (!next) return nullptr;
    next->bytes = count;
    stats.live = stats.live - old + count;
    stats.peak = std::max(stats.peak, stats.live);
    if (fresh) ++stats.blocks;
    return next + 1;
}
void *allocate(size_t count, void **) { return resize(nullptr, count); }
void release(void *memory, void **) {
    if (!memory) return;
    auto *h = static_cast<Header *>(memory) - 1;
    stats.live -= h->bytes;
    --stats.blocks;
    std::free(h);
}
void *reallocate(void *memory, size_t count, void **) {
    if (count) return resize(memory, count);
    release(memory, nullptr);
    return nullptr;
}

// Heap pages may stay committed after free. These values give context only.
// Per-session outstanding callback allocations are the actual assertion.
void report(int attempts) {
    PROCESS_MEMORY_COUNTERS_EX memory{};
    DWORD handles = 0;
    if (!GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS *>(&memory),
                              sizeof(memory)) || !GetProcessHandleCount(GetCurrentProcess(), &handles)) {
        qWarning("Process resource counters unavailable");
        return;
    }
    std::printf("attempts=%d working_KiB=%zu private_KiB=%zu handles=%lu\n",
                attempts, memory.WorkingSetSize / 1024, memory.PrivateUsage / 1024, handles);
}
} // namespace

extern "C" {
LIBSSH2_SESSION *__real_libssh2_session_init_ex(LIBSSH2_ALLOC_FUNC((*a)), LIBSSH2_FREE_FUNC((*f)),
                                               LIBSSH2_REALLOC_FUNC((*r)), void *context);
LIBSSH2_SESSION *__wrap_libssh2_session_init_ex(LIBSSH2_ALLOC_FUNC((*a)), LIBSSH2_FREE_FUNC((*f)),
                                               LIBSSH2_REALLOC_FUNC((*r)), void *context) {
    if (a || f || r) std::abort();
    ++stats.opened;
    return __real_libssh2_session_init_ex(allocate, release, reallocate, context);
}
int __real_libssh2_session_free(LIBSSH2_SESSION *session);
int __wrap_libssh2_session_free(LIBSSH2_SESSION *session) {
    ++stats.freed;
    return stats.lastResult = __real_libssh2_session_free(session);
}
}

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    const bool live = qEnvironmentVariable("EMBWAVE_SSH_MEMORY") == "1";
    SshConfig cfg;
    cfg.host = "127.0.0.1";
    cfg.user = "fixture";
    cfg.intervalMs = 500;
    cfg.binaryRoot = QDir(QCoreApplication::applicationDirPath()).filePath("collectors");
    int port = 0;
    if (live) {
        port = qEnvironmentVariable("EMBWAVE_A_PORT").toUShort();
        cfg.user = qEnvironmentVariable("EMBWAVE_A_USER");
        cfg.privateKey = qEnvironmentVariable("EMBWAVE_FLEET_KEY");
        cfg.fingerprint = qEnvironmentVariable("EMBWAVE_A_FINGERPRINT");
        if (!port || cfg.user.isEmpty() || !QFileInfo(cfg.privateKey).isFile() ||
            cfg.fingerprint.size() != 50 || !cfg.fingerprint.startsWith("SHA256:")) return 2;
    }

    // Default: a dedicated loopback socket hangs up during negotiation.
    // Opt-in: alternate an abrupt local relay cut and STOP on the first
    // received collector frame, using a test-only pinned SSH endpoint.
    const auto attempt = [&](int i) {
        const bool cut = live && i % 2 == 0;
        live_test::Relay relay(cfg.host, port);
        QTcpServer offline;
        if (live) {
            if (!relay.listen(QHostAddress::LocalHost)) return 1;
            cfg.port = relay.serverPort();
        } else {
            if (!offline.listen(QHostAddress::LocalHost)) return 1;
            cfg.port = offline.serverPort();
            QObject::connect(&offline, &QTcpServer::newConnection, [&offline] {
                auto *p = offline.nextPendingConnection();
                if (p->bytesAvailable()) p->abort();
                else QObject::connect(p, &QTcpSocket::readyRead, p, &QTcpSocket::abort);
            });
        }

        QEventLoop loop;
        SshResult result{};
        int frames = 0;
        auto worker = std::unique_ptr<QThread>(QThread::create([&] {
            SshCallbacks callbacks;
            callbacks.cancelled = [&] { return !cut && frames > 0; };
            callbacks.frame = [&](QByteArray, QString) {
                if (++frames == 1 && cut)
                    QMetaObject::invokeMethod(&relay, &live_test::Relay::cut, Qt::QueuedConnection);
                return true;
            };
            result = runSsh(cfg, callbacks);
        }));
        QObject::connect(worker.get(), &QThread::finished, &loop, &QEventLoop::quit);
        worker->start();
        loop.exec();
        worker->wait();
        if (stats.lastResult || stats.opened != i + 1 || stats.freed != stats.opened ||
            stats.live || stats.blocks || !stats.peak || (live && !frames) ||
            result.code != (live && !cut ? SshResult::Stopped : SshResult::Retry)) {
            qCritical() << "attempt" << i + 1 << result.code << result.message
                        << "opened/freed" << stats.opened << stats.freed
                        << "free_rc" << stats.lastResult << "bytes/blocks/peak"
                        << stats.live << stats.blocks << stats.peak << "frames" << frames;
            return 1;
        }
        return 0;
    };
    const int count = live ? 12 : 100;
    for (int i = 1; i <= count; ++i) {
        if (attempt(i - 1)) return 1;
        if (i == 4 || i == count) report(i);
    }
    std::printf("sessions=%d released=%d peak_bytes=%zu final_bytes=%zu final_blocks=%zu\n",
                stats.opened, stats.freed, stats.peak, stats.live, stats.blocks);
    return 0;
}
