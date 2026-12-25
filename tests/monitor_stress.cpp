// Opt-in Windows -> WSL test. Isolated settings, loopback only, pre-pinned keys.
#include "session.h"
#include "ssh_ui_helpers.h"
#include "window.h"

#include <QApplication>
#include <QDialog>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QProcess>
#include <QSettings>
#include <QTemporaryDir>
#include <QTest>
#include <cmath>
#include <cstdio>
#include <memory>
#ifdef Q_OS_WIN
#include <windows.h>
#include <psapi.h>
#endif

using namespace monitor;
using namespace live_test;

namespace {
void report(QJsonObject row) {
    const auto bytes = QJsonDocument(row).toJson(QJsonDocument::Compact);
    std::puts(bytes.constData());
    std::fflush(stdout);
}

struct Endpoint {
    QString user, pin;
    quint16 port;
    explicit Endpoint(const char *prefix) {
        const auto env = [prefix](const char *suffix) {
            return qEnvironmentVariable((QByteArray(prefix) + suffix).constData());
        };
        user = env("_USER");
        pin = env("_FINGERPRINT");
        port = env("_PORT").toUShort();
    }
    bool valid() const { return !user.isEmpty() && port && pin.startsWith("SHA256:") && pin.size() == 50; }
};

QStringList command(const QStringList &args) {
    return QStringList{"-d", qEnvironmentVariable("EMBWAVE_PROCESS_WSL"), "--exec"} + args;
}

struct Population {
    QProcess load;
    bool start(int duration, bool churn) {
        load.setProcessChannelMode(QProcess::ForwardedErrorChannel);
        load.start("wsl.exe", command({"python3", "tests/process_load.py", "--seconds",
                                      QString::number(duration + 60 + duration / 30), "--churn", churn ? "8" : "0"}));
        return load.waitForReadyRead(15000) && load.readLine().startsWith("ready");
    }
    ~Population() {
        load.closeWriteChannel();
        if (load.state() != QProcess::NotRunning) load.waitForFinished(10000);
    }
};

QJsonObject counts(const ScanCounts &s) {
    return {{"vanished", qint64(s.vanished)}, {"denied", qint64(s.denied)},
            {"read_error", qint64(s.readError)}, {"malformed", qint64(s.malformed)},
            {"capped", qint64(s.capped)}, {"duplicate", qint64(s.duplicate)},
            {"uid_missing", qint64(s.uidMissing)}, {"path_missing", qint64(s.pathMissing)},
            {"scan_failed", qint64(s.scanFailed)}, {"self_missing", qint64(s.selfMissing)}};
}

QJsonObject timing(const TimingStats &s) {
    return {{"window", s.device.count}, {"device_ms", s.device.meanMs},
            {"device_p95_ms", s.device.p95Ms}, {"device_max_ms", s.device.maxMs},
            {"arrival_ms", s.arrival.meanMs}, {"arrival_p95_ms", s.arrival.p95Ms},
            {"arrival_max_ms", s.arrival.maxMs}, {"span_s", s.spanSec},
            {"clock_ppm", s.driftPpm}, {"clock_mad_ppm", s.driftMadPpm},
            {"mono_vs_raw_ppm", s.monoVsRawPpm}, {"raw_vs_pc_ppm", s.rawVsPcPpm}};
}

struct Stats {
    const char *device;
    QFile *trace;
    TimingStats latest;
    ScanCounts reasons;
    int missed = 0, historyRows = 0, incompleteUnknown = 0;
    qint64 historyPoints = 0;
    Stats(const char *id, QFile *log) : device(id), trace(log) {}
    Stats() : Stats("A", nullptr) {}
    int n = 0, cpuSamples = 0, partial = 0, tracked = 0, sshSamples = 0;
    double cpu = 0, sshCpu = 0, samples = 0, peakMs = 0, peakRSS = 0, processes = 0;
    qint64 skipped = 0, dropped = 0, coalesced = 0;
    QString session;
    quint64 seq = 0;
    qint64 prevSkipped = 0, prevDropped = 0, prevCoalesced = 0;
    int sessions = 0;
    int maxCollectors = 0, lastCollectors = 0, maxRows = 0;
    bool observe(const Device &d) {
        if (!d.online || (seq == d.sequence && session == d.sessionId)) return true;
        if (session != d.sessionId) {
            session = d.sessionId;
            ++sessions;
            seq = prevSkipped = prevDropped = prevCoalesced = 0;
        }
        if (d.sequence <= seq || d.processEvents.size() > 128 || d.events.size() > 32 ||
            d.cpuHistory.size() > 60000 / d.intervalMs + 1 ||
            d.processes.size() > qsizetype(d.processCount + 4096)) return false;
        ++n;
        missed += int(d.sequence - seq - 1);
        seq = d.sequence;
        latest = d.timing;
        const auto &health = d.processHealth;
        reasons.add(health.current);
        partial += !d.processesComplete && !health.disabled;
        incompleteUnknown += !d.processesComplete && !health.available;
        if (trace && trace->isOpen()) {
            // Times are exact integer nanoseconds. Never log profiles, PIDs,
            // executable paths, keys, or the remote session identifier.
            QJsonObject frame{{"board", QString::fromLatin1(device)}, {"session", sessions},
                {"seq", qint64(seq)}, {"device_ns", QString::number(d.deviceNs)},
                {"pc_ns", QString::number(d.receivedNs)}, {"interval_ms", d.intervalMs},
                {"complete", d.processesComplete}, {"skipped_processes", qint64(d.skippedProcesses)},
                {"skipped_intervals", qint64(d.skippedIntervals)}};
            if (d.rawNs) frame["raw_ns"] = QString::number(d.rawNs);
            if (health.available) frame["reasons"] = counts(health.current);
            const auto bytes = QJsonDocument(frame).toJson(QJsonDocument::Compact) + '\n';
            if (trace->write(bytes) != bytes.size()) return false;
        }
        if (std::isfinite(d.collectorCpu)) {
            ++cpuSamples;
            cpu += d.collectorCpu;
        }
        // Count sshd only along this collector's parent chain.
        int parent = 0;
        lastCollectors = 0;
        historyRows = int(d.processes.size());
        historyPoints = 0;
        maxRows = std::max(maxRows, int(d.processes.size()));
        for (const auto &p : d.processes) {
            if (p.cpuHistory.size() > 600000 / d.intervalMs + 1) return false;
            historyPoints += p.cpuHistory.size() + p.rssHistory.size() + p.threadHistory.size();
            if (!p.exited && !p.uncertain && p.name == "embwave-collect") ++lastCollectors;
            if (!p.exited && p.pid == d.collectorPid) {
                parent = p.parentPid;
                tracked += p.historySeconds == 600;
            }
        }
        maxCollectors = std::max(maxCollectors, lastCollectors);
        bool found = false;
        for (int depth = 0; parent > 1 && depth < 12; ++depth) {
            const auto it = std::find_if(d.processes.cbegin(), d.processes.cend(),
                [parent](const Process &p){ return p.pid == parent && !p.exited && !p.uncertain; });
            if (it == d.processes.cend()) break;
            if (it->name.startsWith("sshd") && std::isfinite(it->cpu)) {
                found = true;
                sshCpu += it->cpu;
            }
            parent = it->parentPid;
        }
        sshSamples += found;
        processes += d.processCount;
        samples += d.sampleMs;
        peakMs = std::max(peakMs, d.sampleMs);
        peakRSS = std::max(peakRSS, d.collectorMiB);
        skipped += qint64(d.skippedIntervals) - prevSkipped;
        dropped += qint64(d.droppedSnapshots) - prevDropped;
        coalesced += qint64(d.coalesced) - prevCoalesced;
        prevSkipped = d.skippedIntervals;
        prevDropped = d.droppedSnapshots;
        prevCoalesced = d.coalesced;
        return true;
    }
    QJsonObject json() const {
        QJsonObject obj{{"samples", n}, {"sessions", sessions}, {"partial", partial}, {"tracked", tracked},
                        {"skipped", skipped}, {"dropped", dropped}, {"coalesced", coalesced}};
        if (n) {
            obj["missed_observations"] = missed;
            obj["unknown_partial"] = incompleteUnknown;
            obj["observed_reasons"] = counts(reasons);
            obj["latest_timing"] = timing(latest);
            obj["history_rows"] = historyRows;
            obj["history_points"] = historyPoints;
            obj["peak_rows"] = maxRows;
            obj["peak_collectors"] = maxCollectors;
            obj["last_collectors"] = lastCollectors;
            obj["avg_processes"] = processes / n;
            obj["sample_ms"] = samples / n;
            obj["max_sample_ms"] = peakMs;
            obj["peak_rss_MiB"] = peakRSS;
        }
        if (cpuSamples) obj["collector_cpu_pct"] = cpu / cpuSamples;
        if (sshSamples) obj["ssh_cpu_pct"] = sshCpu / sshSamples;
        return obj;
    }
};

void memory(QJsonObject &row) {
#ifdef Q_OS_WIN
    PROCESS_MEMORY_COUNTERS_EX c{};
    DWORD handles = 0;
    if (GetProcessHandleCount(GetCurrentProcess(), &handles)) row["handles"] = int(handles);
    row["widgets"] = int(QApplication::allWidgets().size());
    row["gdi"] = int(GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS));
    row["user_handles"] = int(GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS));
    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&c), sizeof(c))) {
        row["working_MiB"] = c.WorkingSetSize / 1048576.;
        row["peak_working_MiB"] = c.PeakWorkingSetSize / 1048576.;
        row["private_MiB"] = c.PrivateUsage / 1048576.;
    }
#else
    Q_UNUSED(row);
#endif
}

struct Run {
    Endpoint a{"EMBWAVE_A"}, b{"EMBWAVE_B"};
    Relay relay{"127.0.0.1", a.port};
    std::unique_ptr<Window> window;
    QList<Session *> targets;
    int firstMs = 0;
    qint64 deployBytes = 0;

    bool fail(const char *why) {
        qCritical() << why;
        for (auto *s : std::as_const(targets)) qCritical() << s->state();
        return false;
    }
    bool press(const char *key) {
        auto *button = visible<QPushButton>(*window, key);
        if (!button || !button->isEnabled()) return fail(key);
        button->click();
        return true;
    }
    bool start(bool dual, bool systemOnly, int period) {
        if (!a.valid() || (dual && !b.valid()) || !relay.listen(QHostAddress::LocalHost))
            return fail("invalid endpoint");
        QSettings settings(QSettings::IniFormat, QSettings::UserScope, "EmbWave", "desktop");
        settings.clear();
        settings.beginWriteArray("devices", 1 + dual);
        for (int i = 0; i <= int(dual); ++i) {
            settings.setArrayIndex(i);
            settings.setValue("alias", i ? "WSL B" : "WSL A");
            settings.setValue("host", "127.0.0.1");
            settings.setValue("port", i ? b.port : relay.serverPort());
            settings.setValue("user", i ? b.user : a.user);
            settings.setValue("key", qEnvironmentVariable("EMBWAVE_FLEET_KEY"));
            settings.setValue("intervalMs", period);
        }
        settings.endArray();
        settings.sync();
        window = std::make_unique<Window>();
        window->show();
        for (auto *o : window->findChildren<QObject *>())
            if (auto *s = dynamic_cast<Session *>(o)) targets << s;
        if (targets.size() != 1 + dual) return fail("profile mismatch");
        QElapsedTimer since;
        since.start();
        for (auto *s : std::as_const(targets)) {
            s->transport = [systemOnly](SshConfig cfg, const SshCallbacks &cb) {
                cfg.systemOnly = systemOnly;
                return runSsh(cfg, cb);
            };
            s->start({}, s->profile().port == relay.serverPort() ? a.pin : b.pin);
        }
        const auto ready = [&] {
            for (auto *s : std::as_const(targets)) if (!s->device().online) return false;
            return true;
        };
        if (!QTest::qWaitFor(ready, 15000)) return fail("first snapshot");
        firstMs = since.elapsed();
        deployBytes = relay.bytes;
        if (targets.first()->profile().port != relay.serverPort() ||
            targets.first()->device().intervalMs != period ||
            systemOnly != (targets.first()->device().processCount == 0)) return fail("configuration");
        return true;
    }
    bool stop() {
        for (auto *s : std::as_const(targets)) s->stop();
        const bool done = QTest::qWaitFor([&] {
            for (auto *s : std::as_const(targets)) if (s->active()) return false;
            return true;
        }, 7000);
        for (auto *s : std::as_const(targets))
            if (!done || s->state() != "已断开") return fail("cleanup not confirmed");
        return true;
    }
};

bool stability(bool dual, int seconds) {
    Population population;
    Run run;
    QFile trace(qEnvironmentVariable("EMBWAVE_FRAME_LOG"));
    if (!trace.fileName().isEmpty() && !trace.open(QIODevice::WriteOnly | QIODevice::NewOnly))
        return run.fail("cannot create a new frame log");
    if (!population.start(seconds, dual)) return run.fail("process fixture");
    if (!run.start(dual, false, 1000)) return false;
    QElapsedTimer timer;
    timer.start();
    auto *primary = run.targets.first();
    const auto secondSession = run.targets.last()->device().sessionId;
    Stats a("A", &trace), b("B", &trace);
    int previous = -1, cuts = 0, restores = 0, maxRecovery = 0;
    qint64 cutAt = -1, frozenAt = -1, maxGap = 0, last = 0;
    QString cutSession;
    const char *lastAction = "ready";
    qint64 actionAt = 0, lastCutAt = -1, lastRestoreAt = -1;
    const auto mark = [&](const char *action) {
        lastAction = action;
        actionAt = timer.elapsed();
    };
    const auto press = [&](const char *key, const char *action) {
        mark(action);
        return run.press(key);
    };
    while (true) {
        QTest::qWait(20);
        const qint64 elapsed = timer.elapsed();
        const qint64 gap = elapsed - last;
        maxGap = std::max(maxGap, gap);
        last = elapsed;
        const int tick = int(elapsed / 1000);
        if (population.load.state() != QProcess::Running) return run.fail("process fixture lost");
        if (tick > previous + 1) {
            // This gap is absent from the last periodic report. Keep the diagnostic
            // on stderr so neither JSONL stream gains an extra sample.
            const auto now = LiveModel::receiptTimeNs();
            const auto snapshot = [now](const Device &d, const Stats &stats) {
                QJsonObject obj{{"online", d.online}, {"seq", qint64(d.sequence)},
                                {"observed_seq", qint64(stats.seq)},
                                {"observed_sessions", stats.sessions}};
                if (d.receivedNs && d.receivedNs <= now)
                    obj["receipt_age_ms"] = (now - d.receivedNs) / 1e6;
                return obj;
            };
            QJsonObject event{{"event", "event_loop_stall"}, {"phase", dual ? "soak" : "budget"},
                              {"elapsed_ms", elapsed}, {"event_loop_gap_ms", gap},
                              {"previous_tick_s", previous}, {"current_tick_s", tick},
                              {"last_action", lastAction}, {"last_action_ms", actionAt},
                              {"cuts", cuts}, {"restores", restores}, {"cut_pending", cutAt >= 0},
                              {"a", snapshot(primary->device(), a)}};
            if (dual) event["b"] = snapshot(run.targets.last()->device(), b);
            if (lastCutAt >= 0) event["last_cut_ms"] = lastCutAt;
            if (lastRestoreAt >= 0) event["last_restore_ms"] = lastRestoreAt;
            const auto bytes = QJsonDocument(event).toJson(QJsonDocument::Compact);
            std::fprintf(stderr, "%s\n", bytes.constData());
            std::fflush(stderr);
            return run.fail("event loop stalled or system suspended");
        }
        if (tick != previous) {
            previous = tick;
            if (tick % 10 == 0 || tick >= seconds) {
                QJsonObject row{{"phase", dual ? "soak" : "budget"}, {"elapsed_ms", elapsed},
                    {"start_ms", run.firstMs}, {"deploy_bytes", run.deployBytes},
                    {"ssh_KBps", (run.relay.bytes - run.deployBytes) / double(elapsed)},
                    {"event_loop_max_ms", maxGap}, {"cuts", cuts}, {"restores", restores},
                    {"max_recovery_ms", maxRecovery}, {"a", a.json()}};
                if (dual) row["b"] = b.json();
                memory(row);
                row["window_objects"] = int(run.window->findChildren<QObject *>().size());
                if (trace.isOpen() && !trace.flush()) return run.fail("frame log flush");
                report(row);
            }
            if (tick >= seconds) break;
            if (dual) {
                switch (tick % 60) {
                case 2: if (!press("nav1", "processes")) return false; break;
                case 6: if (!press("pause", "pause")) return false;
                    frozenAt = run.window->property("liveSeq").toLongLong();
                    break;
                case 9:
                    if (run.window->property("liveSeq").toLongLong() != frozenAt ||
                        qint64(primary->device().sequence) <= frozenAt || !press("pause", "resume"))
                        return run.fail("pause/resume");
                    break;
                case 12: if (!press("nav2", "dashboard") || !press("editDashboard", "edit")) return false; break;
                case 17: if (!press("dashboardCancel", "cancel_edit")) return false; break;
                case 22:
                    if (tick + 15 < seconds && tick % 600 == 22) {
                        cutAt = elapsed;
                        cutSession = primary->device().sessionId;
                        mark("cut_a");
                        lastCutAt = actionAt;
                        run.relay.cut();
                        ++cuts;
                    }
                    break;
                case 37: if (!press("device1", "select_b")) return false; break;
                case 43: if (!press("device0", "select_a") || !press("nav0", "overview")) return false; break;
                }
            }
        }
        const auto &d = primary->device();
        if (!a.observe(d)) return run.fail("history A");
        if (dual) {
            const auto &other = run.targets.last()->device();
            if (!other.online || other.sessionId != secondSession || !b.observe(other))
                return run.fail("unaffected session");
        }
        if (cutAt >= 0) {
            if (elapsed - cutAt > 15000) return run.fail("recovery timeout");
            if (d.online && d.sessionId != cutSession) {
                maxRecovery = std::max(maxRecovery, int(elapsed - cutAt));
                ++restores;
                lastRestoreAt = elapsed;
                cutAt = -1;
            }
        } else if (!d.online) return run.fail("unexpected disconnect");
    }
    if (restores != cuts || a.n < seconds * 0.8 || (dual && b.n < seconds * 0.9) ||
        a.processes / a.n < 450) return run.fail("insufficient coverage");
    if (dual && (!cuts || a.lastCollectors != 1 || b.lastCollectors != 1))
        return run.fail("expected one collector per isolated WSL target");
    if (!run.press("connectionLog")) return false;
    auto *label = visible<QLabel>(*run.window, "collectorHealth");
    auto *clock = visible<QLabel>(*run.window, "clockRate");
    auto *scan = visible<QLabel>(*run.window, "processHealth");
    if (!label || !label->text().contains("RSS") || label->text().contains("%10") ||
        !clock || !scan || !scan->text().contains("累计缺测") || !a.latest.device.count)
        return run.fail("collector diagnostics");
    const auto dir = qEnvironmentVariable("EMBWAVE_TEST_SCREENSHOTS");
    if (!dir.isEmpty() && QDir().mkpath(dir))
        label->window()->grab().save(dir + "/health.png");
    return run.stop();
}

bool probe(int rate, char group, int round) {
    Run run;
    if (group != 'A' && !run.start(false, group == 'B', group == 'D' ? 500 : 1000)) return false;
    if (group == 'D' && !run.press("nav2")) return false;
    if (group == 'C' && !run.press("nav1")) return false;
    QProcess child;
    child.setProcessChannelMode(QProcess::ForwardedErrorChannel);
    child.start("wsl.exe", command({qEnvironmentVariable("EMBWAVE_PROBE", "build-linux/throughput_probe"),
        "--mbps", QString::number(rate), "--seconds", "8", "--warmup", "2", "--per-second"}));
    if (!child.waitForStarted(5000)) return run.fail("probe start");
    QElapsedTimer t;
    t.start();
    Stats stats;
    int cuts = 0, stall = 0, timeout = 0;
    while (child.state() != QProcess::NotRunning) {
        QTest::qWait(15);
        if (t.elapsed() > 18000) return run.fail("probe timeout");
        if (group == 'A') continue;
        const auto &d = run.targets.first()->device();
        if (!stats.observe(d)) return run.fail("probe history");
        if (group == 'E' && cuts < 2 && t.elapsed() >= 2800 + 3700 * cuts) {
            run.relay.cut();
            ++cuts;
        } else if (group == 'F') {
            if (!stall && t.elapsed() >= 2400) {
                stall = t.elapsed();
                run.relay.stalled = true;
            }
            if (stall && !d.online && !timeout) timeout = t.elapsed() - stall;
        }
    }
    QJsonObject row = QJsonDocument::fromJson(child.readAllStandardOutput()).object();
    if (child.exitCode() || row["expected_frames"].toInt() != 8000 || row["target_MBps"].toInt() != rate)
        return run.fail("probe output");
    row["group"] = QString(QChar::fromLatin1(group));
    row["round"] = round;
    row["monitor"] = stats.json();
    row["ssh_bytes"] = run.relay.bytes;
    if (group == 'F') {
        row["stall_to_offline_ms"] = timeout;
        run.relay.cut();
    }
    report(row);
    if (group == 'A') return true;
    auto *session = run.targets.first();
    if ((group == 'D' && !stats.tracked) || (group == 'E' && stats.sessions < 3) ||
        (group == 'F' && !timeout) || (group < 'E' && stats.sessions != 1))
        return run.fail("missing monitoring condition");
    if (!QTest::qWaitFor([&]{ return session->device().online; }, 15000)) return run.fail("post-fault recovery");
    return run.stop();
}
} // namespace

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    const QString mode = qEnvironmentVariable("EMBWAVE_BENCH");
    if (mode.isEmpty()) return 77;
    QTemporaryDir temp;
    if (!temp.isValid() || !QFileInfo(qEnvironmentVariable("EMBWAVE_FLEET_KEY")).isFile() ||
        !qEnvironmentVariable("EMBWAVE_PROCESS_WSL").startsWith("Ubuntu-")) return 2;
    for (auto scope : {QSettings::UserScope, QSettings::SystemScope})
        QSettings::setPath(QSettings::IniFormat, scope, temp.path());
    if (mode == "stall") return probe(375, 'F', 1) ? 0 : 1;
    if (mode == "matrix") {
        for (int round : {1, 2})
            for (int rate : {375, 200})
                for (char group : (round == 1 ? QByteArray("ABCDEF") : QByteArray("FEDCBA")))
                    if (!probe(rate, group, round)) return 1;
        return 0;
    }
    if (mode != "soak" && mode != "budget") return 2;
    const int seconds = qEnvironmentVariable("EMBWAVE_SECONDS", "75").toInt();
    if (seconds < 60 || seconds > 86400) return 2;
    return stability(mode == "soak", seconds) ? 0 : 1;
}
