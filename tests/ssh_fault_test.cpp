#include "ssh_transport.h"

#include <libssh2_sftp.h>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
#include <QTcpServer>

using namespace monitor;
using namespace monitor::ssh_detail;

#define CHECK(expr) do { if (!(expr)) { qCritical("SSH fault check failed at line %d: %s", __LINE__, #expr); return 1; } } while (false)

namespace {

// Opt in to running the actual generated deployment shell in disposable
// Linux directories. No SSH daemon, account credentials or real collector.
bool checkDeploymentShell(const QString& distribution) {
    QProcess process;
    process.setWorkingDirectory(QFileInfo(QString::fromUtf8(__FILE__)).absolutePath());
    process.setProcessChannelMode(QProcess::ForwardedErrorChannel);
#ifdef Q_OS_WIN
    process.start("wsl.exe", {"-d", distribution, "--exec", "python3", "-u", "ssh_deployment_faults.py"});
#else
    Q_UNUSED(distribution)
    process.start("python3", {"-u", "ssh_deployment_faults.py"});
#endif
    if (!process.waitForStarted(3000) || !process.waitForReadyRead(7000)) return false;
    SshConfig config;
    config.remoteDir = QString::fromUtf8(process.readLine().trimmed());
    if (!config.remoteDir.startsWith("/tmp/embwave-fault-")) return false;
    config.systemOnly = true;
    const auto plan = deployment(config);
    process.write(QJsonDocument(QJsonArray{QString::fromUtf8(plan.directory),
                                           QString::fromUtf8(plan.command)}).toJson(QJsonDocument::Compact));
    process.closeWriteChannel();
    return process.waitForFinished(8000) && process.exitStatus() == QProcess::NormalExit
        && process.exitCode() == 0;
}

} // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    SshConfig config;
    config.host = "127.0.0.1";
    config.user = "test";
    config.password = "redacted-test-marker";
    SshCallbacks callbacks;
    callbacks.frame = [](QByteArray, QString) { return true; };
    int stages = 0;
    callbacks.stage = [&](const QString&) { ++stages; };
    for (const auto* path : {"relative", "/tmp/..", "/tmp/./dir", "/tmp/$(echo)", "/tmp/\n", "/tmp/\"x"}) {
        config.remoteDir = path;
        const auto result = runSsh(config, callbacks);
        CHECK(result.code == SshResult::Fatal && result.message.contains("临时目录"));
    }
    config.remoteDir = "/tmp/试用 目录//";
    config.intervalMs = 999;
    CHECK(runSsh(config, callbacks).code == SshResult::Fatal);
    CHECK(!stages); // Fail locally before opening a connection or prompting for trust.
    config.intervalMs = 500;
    const auto full = deployment(config);
    CHECK(full.directory.startsWith("/tmp/试用 目录/embwave-"));
    CHECK(full.command.contains("--interval-ms 500") && !full.command.contains("--system-only"));
    config.systemOnly = true;
    const auto baseline = deployment(config);
    CHECK(full.directory != baseline.directory);
    CHECK(baseline.command.contains("--managed --system-only"));
    CHECK(!baseline.command.contains(config.password));
    auto watch=config;
    watch.systemOnly=false;
    watch.watchPid=1234;
    watch.watchStart=45678;
    watch.watchBoot="01234567-89ab-cdef-0123-456789abcdef";
    CHECK(deployment(watch).command.contains("--watch 1234 45678 01234567-89ab-cdef-0123-456789abcdef\n"));
    watch.watchBoot+="\n";
    CHECK(runSsh(watch,callbacks).code==SshResult::Fatal && !stages);
    watch.watchBoot="not-a-boot-id";
    CHECK(runSsh(watch,callbacks).code==SshResult::Fatal && !stages);

    for (const auto status : {71, 72, 73, 74, 75, 76, 77, 78, 79, 80, 81, 126, 127, 2}) {
        auto result = remoteFailure(status, config.password, false);
        CHECK(result.code == SshResult::Fatal && !result.message.isEmpty());
        CHECK(!result.message.contains(QString::fromUtf8(config.password)));
    }
    CHECK(remoteFailure(126, {}, false).message.contains("noexec"));
    CHECK(remoteFailure(79, {}, false).message.contains("未确认远端清理"));
    const auto abi = remoteFailure(127, "GLIBCXX_3.4 redacted-test-marker", false);
    CHECK(abi.code == SshResult::Fatal && abi.message.contains("运行库") && !abi.message.contains("marker"));
    CHECK(remoteFailure(1, "heartbeat timeout", false).message.contains("心跳超时"));
    CHECK(remoteFailure(1, "output timeout", false).message.contains("输出超时"));
    CHECK(remoteFailure(1, {}, true).message.contains("帧传输中断"));
    CHECK(remoteFailure(0, {}, false).code == SshResult::Retry);
    CHECK(sftpFailure(LIBSSH2_FX_CONNECTION_LOST, {}).code == SshResult::Retry);
    CHECK(sftpFailure(LIBSSH2_FX_PERMISSION_DENIED, {}).message.contains("写入权限"));
    CHECK(sftpFailure(LIBSSH2_FX_OP_UNSUPPORTED, {}).message.contains("子系统"));
    for (const auto status : {LIBSSH2_FX_NO_SPACE_ON_FILESYSTEM, LIBSSH2_FX_QUOTA_EXCEEDED}) {
        auto result = sftpFailure(status, {});
        CHECK(result.code == SshResult::Fatal && result.message.contains("空间不足"));
    }

    // Partial reads must leave the buffer intact and cannot count as complete
    // snapshots. A malformed header must never trigger a payload allocation.
    QByteArray wire = QByteArray::fromHex("000000036100620000000163");
    for (qsizetype length = 0; length < 7; ++length) {
        auto prefix = wire.first(length);
        CHECK(takeFrame(prefix).isEmpty() && prefix == wire.first(length));
    }
    CHECK(takeFrame(wire) == QByteArray("a\0b", 3));
    CHECK(takeFrame(wire) == "c" && wire.isEmpty());
    for (auto prefix : {"00000000", "01000001", "ffffffff"}) {
        auto invalid = QByteArray::fromHex(prefix);
        try {
            takeFrame(invalid);
            CHECK(false);
        } catch (const SshResult& error) {
            CHECK(error.code == SshResult::Fatal && error.message.contains("帧长度"));
        }
    }

    // Listen on loopback, accept TCP and never send an SSH banner. The real
    // libssh2 handshake must be cancellable and subject to its stage deadline.
    QTcpServer silent;
    CHECK(silent.listen(QHostAddress::LocalHost));
    config.port = silent.serverPort();
    QElapsedTimer timer;
    timer.start();
    callbacks.cancelled = [&] { return timer.elapsed() > 100; };
    CHECK(runSsh(config, callbacks).code == SshResult::Stopped);
    CHECK(timer.elapsed() < 2000);
    callbacks.cancelled = {};
    timer.restart();
    const auto timeout = runSsh(config, callbacks);
    CHECK(timeout.code == SshResult::Retry && timeout.message.contains("核对主机身份"));
    CHECK(timeout.message.contains("超时") && !timeout.message.contains("marker"));
    CHECK(timer.elapsed() >= 4500 && timer.elapsed() < 8000);
    qInfo("PASS: deployment validation, SSH/SFTP faults, framing, handshake timeout and cancellation");

    const auto distro = qEnvironmentVariable("EMBWAVE_FAULT_WSL");
    if (!distro.isEmpty()) {
        CHECK(checkDeploymentShell(distro));
        qInfo("PASS: Linux shell deployment, cancellation, checksum and cleanup isolation");
    }
    return 0;
}
