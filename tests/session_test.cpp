#include "build_info.h"
#include "snapshot.pb.h"
#include "session.h"

#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QTest>
#include <atomic>

using namespace monitor;

#define CHECK(expr) do { if (!(expr)) { qCritical("Session check failed at line %d: %s", __LINE__, #expr); return 1; } } while (false)

namespace {

Profile profile(const char *name, bool reconnect = true) {
    Profile p;
    p.host = QString::fromLatin1(name) + ".invalid";
    p.alias = QString::fromLatin1(name);
    p.user = "fixture";
    p.port = 2222;
    p.reconnect = reconnect;
    return p;
}

// A small but valid first frame from a new collector process. Nothing in this
// test opens a socket or reads credentials, configuration, or a host key file.
QByteArray firstFrame(int generation) {
    embwave::v1::Snapshot f;
    f.set_schema_version(1);
    f.set_session_id(generation == 1 ? "session-A" : "session-B");
    f.set_monotonic_ns(generation * 2'000'000'000ULL);
    f.set_seq(1);
    f.set_interval_ms(1000);
    auto *host = f.mutable_host();
    host->set_hostname("board");
    host->set_arch("aarch64");
    host->set_boot_id("same-boot");
    host->set_clock_ticks(100);
    host->set_page_size(4096);
    auto *collector = f.mutable_collector();
    collector->set_pid(100 + generation);
    collector->set_version(monitor::clientVersion);
    collector->set_sample_us(123);
    collector->set_rss_bytes(4096);
    f.set_cpu_complete(false);
    f.set_network_complete(false);
    f.set_filesystems_complete(false);
    f.mutable_memory()->set_total_bytes(2'000'000'000);
    f.set_processes_complete(true);
    f.set_skipped_processes(0);
    f.set_process_count(1);
    f.set_thread_count(1);
    auto *p = f.add_processes();
    p->set_name("embwave-collect");
    p->set_pid(collector->pid());
    p->set_ppid(1);
    p->set_start_ticks(100 * generation);
    p->set_state("R");
    p->set_threads(1);
    p->set_cpu_ticks(0);
    p->set_rss_bytes(4096);
    p->set_virt_bytes(8192);
    return QByteArray::fromStdString(f.SerializeAsString());
}

} // namespace

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    const QString pin = "SHA256:" + QString(43, 'A');
    const QString otherPin = "SHA256:" + QString(43, 'B');
    const QByteArray secret("test-input");

    // All captured state outlives the workers, including on early test failure.
    std::atomic<int> connects{0}, rejections{0}, changes{0}, badPasswords{0}, rawFrames{0};
    std::atomic<quint64> rawNs{0};
    std::atomic<int> cancellations{0}, noRetries{0}, shortRuns{0}, blockedCalls{0};
    std::atomic<bool> badConfig{false}, breakLink{false}, slowStopped{false};
    int approvals = 0, refusals = 0, unexpectedPrompts = 0;
    bool verifiedOnMain = false;
    Session slow(profile("slow")), live(profile("live")), rejected(profile("rejected"));
    Session changed(profile("changed")), auth(profile("auth")), cancel(profile("cancel"));
    Session once(profile("once", false)), unstable(profile("unstable"));

    slow.transport = [&](const SshConfig &, const SshCallbacks &cb) {
        ++blockedCalls;
        cb.stage("仍在等待");
        QDeadlineTimer limit(8000);
        while (!cb.cancelled() && !limit.hasExpired()) QThread::msleep(5);
        slowStopped = cb.cancelled();
        // A transient error racing with a user stop must not re-arm retries.
        return SshResult{SshResult::Retry, "连接中断", {}};
    };
    slow.start(secret, pin);
    CHECK(QTest::qWaitFor([&] { return slow.state() == "仍在等待"; }, 1500));

    live.verify = [&](const QString &fingerprint) {
        ++approvals;
        verifiedOnMain = QThread::currentThread() == app.thread() && live.active();
        return fingerprint == pin;
    };
    live.transport = [&](const SshConfig &c, const SshCallbacks &cb) {
        const int attempt = ++connects;
        if (c.host != "live.invalid" || c.user != "fixture" || c.port != 2222 ||
            c.password != secret || c.fingerprint != (attempt == 1 ? QString() : pin) ||
            QThread::currentThread() == app.thread())
            badConfig = true;
        if (attempt == 1) return SshResult{SshResult::UnknownHost, "首次连接", pin};
        cb.launching();
        if (!cb.frame(firstFrame(attempt - 1), "aarch64"))
            return SshResult{SshResult::Fatal, "无效快照", {}};
        QDeadlineTimer limit(8000);
        while (!cb.cancelled() && !limit.hasExpired()) {
            if (attempt == 2 && breakLink.load()) return SshResult{SshResult::Retry, "网络中断", {}};
            QThread::msleep(5);
        }
        return SshResult{SshResult::Stopped, "关闭", {}};
    };
    live.rawFrame = [&](const QByteArray &payload,quint64 deviceNs) {
        if (!payload.isEmpty()) ++rawFrames;
        rawNs=deviceNs;
    };
    live.start(secret, {});
    live.start("ignored", otherPin); // duplicate start must not replace in-flight settings
    CHECK(QTest::qWaitFor([&] { return live.device().online; }, 2000));
    CHECK(approvals == 1 && verifiedOnMain && !badConfig && connects == 2 &&
          rawFrames == 1 && rawNs > 0);
    CHECK(live.device().sessionId == "session-A" && live.device().name == "live");
    CHECK(slow.active() && !slow.device().online && !slowStopped);

    rejected.verify = [&](const QString &fingerprint) {
        if (fingerprint == pin) ++refusals;
        return false;
    };
    rejected.transport = [&](const SshConfig &c, const SshCallbacks &) {
        ++rejections;
        if (!c.fingerprint.isEmpty()) badConfig = true;
        return SshResult{SshResult::UnknownHost, "首次连接", pin};
    };
    changed.verify = auth.verify = [&](const QString &) { ++unexpectedPrompts; return false; };
    changed.transport = [&](const SshConfig &c, const SshCallbacks &) {
        ++changes;
        if (c.fingerprint != pin) badConfig = true;
        return SshResult{SshResult::KeyChanged, "主机密钥已变更", otherPin};
    };
    auth.transport = [&](const SshConfig &, const SshCallbacks &) {
        ++badPasswords;
        return SshResult{SshResult::Fatal, "密码认证失败", {}};
    };
    cancel.transport = [&](const SshConfig &, const SshCallbacks &) {
        ++cancellations;
        return SshResult{SshResult::Retry, "临时故障", {}};
    };
    once.transport = [&](const SshConfig &, const SshCallbacks &) {
        ++noRetries;
        return SshResult{SshResult::Retry, "禁止自动重连", {}};
    };
    unstable.transport = [&](const SshConfig &, const SshCallbacks &cb) {
        ++shortRuns;
        cb.launching();
        return SshResult{SshResult::Retry, "启动即退出", {}};
    };

    rejected.start(secret, {});
    changed.start(secret, pin);
    auth.start(secret, pin);
    once.start(secret, pin);
    cancel.start(secret, pin);
    unstable.start(secret, pin);
    breakLink = true;
    CHECK(QTest::qWaitFor([&] {
        return !rejected.active() && !changed.active() && !auth.active() && !once.active()
            && cancel.state().contains("秒后重连") && live.state().contains("秒后重连");
    }, 1500));
    CHECK(!live.device().online && live.active() && live.device().sessionId == "session-A");
    CHECK(refusals == 1 && rejected.state().contains("未信任"));
    CHECK(changed.state() == "主机密钥已变更" && auth.state() == "密码认证失败");
    CHECK(!unexpectedPrompts && !badConfig && once.state() == "禁止自动重连");
    cancel.stop();
    CHECK(!cancel.active() && cancel.state() == "已断开");
    CHECK(QTest::qWaitFor([&] { return live.device().online; }, 2400));
    CHECK(live.device().sessionId == "session-B" && live.device().collectorPid == 102 && rawFrames >= 2);
    CHECK(live.device().events.isEmpty() && approvals == 1 && connects == 3 && !badConfig);
    CHECK(slow.active() && !slowStopped);
    slow.stop();
    CHECK(QTest::qWaitFor([&] { return !slow.active(); }, 1000));
    CHECK(slowStopped && live.device().online);
    live.stop();
    CHECK(QTest::qWaitFor([&] { return !live.active(); }, 1000));
    CHECK(!live.device().online && live.state() == "已断开");

    // The fast-exit circuit breaker should fire after the 1 s and 2 s retries.
    // These real event-loop waits also outlast any spurious first retry timer.
    CHECK(QTest::qWaitFor([&] { return !unstable.active(); }, 3500));
    CHECK(shortRuns == 3 && unstable.state().contains("反复退出"));
    CHECK(connects == 3 && blockedCalls == 1 && cancellations == 1 && noRetries == 1);
    CHECK(changes == 1 && badPasswords == 1 && rejections == 1 && unexpectedPrompts == 0);

    // Path requests are sent only after a capability advertisement, and
    // stale boot IDs and recycled PIDs never pass through the subscription.
    std::atomic<int> verified{0};
    Session paths(profile("paths", false));
    paths.setTracked({{"same-boot",101,100},{"same-boot",101,99},{"other-boot",101,100}});
    paths.transport = [&](const SshConfig &, const SshCallbacks &cb) {
        auto failure = SshResult{SshResult::Fatal,"failed",{}};
        embwave::v1::Snapshot f;
        if (!cb.pathUpdate || !cb.pathUpdate().isEmpty() ||
            !f.ParseFromString(firstFrame(1).toStdString())) return failure;
        f.mutable_collector()->set_supports_paths(true);
        if (!cb.frame(QByteArray::fromStdString(f.SerializeAsString()),"aarch64") ||
            cb.pathUpdate()!="PATHS 101:100\n" || !cb.pathUpdate().isEmpty()) return failure;
        ++verified;
        QDeadlineTimer deadline(2000);
        while (!cb.cancelled() && !deadline.hasExpired()) {
            if (cb.pathUpdate()=="PATHS\n") {
                ++verified;
                return SshResult{SshResult::Stopped,"",{}};
            }
            QThread::msleep(5);
        }
        return failure;
    };
    paths.start(secret,pin);
    CHECK(QTest::qWaitFor([&]{return verified==1 && paths.device().online;},1500));
    CHECK(paths.device().processes.front().historySeconds==600);
    paths.setTracked({});
    CHECK(QTest::qWaitFor([&]{return !paths.active() && verified==2;},1500));
    paths.setTracked({{"same-boot",102,200}});
    paths.transport = [&](const SshConfig &, const SshCallbacks &cb) {
        if (cb.frame(firstFrame(2),"aarch64") && cb.pathUpdate().isEmpty()) ++verified;
        return SshResult{SshResult::Stopped,"",{}};
    };
    paths.start(secret,pin);
    CHECK(QTest::qWaitFor([&]{return !paths.active() && verified==3;},1500));

    // Deliberately withhold the event loop until all 100 samples arrived.
    // Only one delivery should survive, with a complete 60-second history.
    std::atomic<bool> sent{false};
    Session burst(profile("burst"));
    burst.transport = [&](const SshConfig &, const SshCallbacks &cb) {
        embwave::v1::Snapshot f;
        f.ParseFromString(firstFrame(1).toStdString());
        for (int i = 1; i <= 100; ++i) {
            f.set_seq(i);
            f.set_monotonic_ns((i+1) * 1'000'000'000ULL);
            if (i > 1) f.set_elapsed_ns(1'000'000'000);
            if (!cb.frame(QByteArray::fromStdString(f.SerializeAsString()), "aarch64"))
                return SshResult{SshResult::Fatal, "frame rejected", {}};
        }
        sent = true;
        while (!cb.cancelled()) QThread::msleep(1);
        return SshResult{SshResult::Stopped, {}, {}};
    };
    burst.start({}, pin);
    QDeadlineTimer timeout(3000);
    while (!sent && !timeout.hasExpired()) QThread::msleep(1);
    CHECK(sent && QTest::qWaitFor([&]{ return burst.device().sequence == 100; }, 1000));
    CHECK(burst.device().coalesced == 99);
    CHECK(burst.device().processes.front().threadHistory.count(1.) == 61);
    burst.stop();
    CHECK(QTest::qWaitFor([&]{ return !burst.active(); }, 1000));
    burst.transport = [](const SshConfig &, const SshCallbacks &cb) {
        cb.frame("invalid", "aarch64");
        return SshResult{SshResult::Retry, "接收失败 · 未确认清理", {}};
    };
    burst.start({}, pin);
    CHECK(QTest::qWaitFor([&]{ return !burst.active(); }, 1000));
    CHECK(burst.state().contains("未确认清理") && burst.state().contains("Protobuf"));
    Session timeoutSession(profile("timeout", false));
    timeoutSession.transport = [&](const SshConfig &, const SshCallbacks &cb) {
        cb.frame(firstFrame(1), "aarch64");
        cb.streamLost("接收超时");
        while (!cb.cancelled()) QThread::msleep(1); // pending cleanup
        return SshResult{SshResult::Retry, "接收超时", {}};
    };
    timeoutSession.start({}, pin);
    CHECK(QTest::qWaitFor([&]{ return timeoutSession.state().contains("已失联"); }, 1500));
    CHECK(!timeoutSession.device().online && timeoutSession.active());
    timeoutSession.stop();
    CHECK(QTest::qWaitFor([&]{ return !timeoutSession.active(); }, 1000));
    return 0;
}
