#include "session.h"

#include <QCoreApplication>
#include <QDir>
#include <QMutexLocker>
#include <algorithm>
#include <utility>

namespace monitor {

bool Session::debugConfig(const ProcessKey &key, SshConfig &out) const {
    const auto &d=device();
    if (!d.online || !canSetInterval() || d.bootId.isEmpty() || config_.fingerprint.isEmpty()
        || std::none_of(d.processes.cbegin(),d.processes.cend(),[&](const Process &p) {
            return !p.exited && !p.uncertain && p.key()==key;
        })) return false;
    out=config_;
    out.password.detach();
    out.watchPid=key.pid;
    out.watchStart=key.started;
    out.watchBoot=key.bootId;
    return true;
}

Session::Session(Profile profile, QObject* parent)
    : QObject(parent), profile_(std::move(profile)), visible_(model_.device()) {
    project();
    config_.host = profile_.host;
    config_.user = profile_.user;
    config_.port = profile_.port;
    config_.privateKey = profile_.privateKey;
    config_.remoteDir = profile_.remoteDir;
    config_.binaryRoot = QDir(QCoreApplication::applicationDirPath()).filePath("collectors");
    retry_.setSingleShot(true);
    connect(&retry_, &QTimer::timeout, this, &Session::attempt);
}

Session::~Session() {
    retry_.stop();
    if (thread_) {
        thread_->requestInterruption();
        thread_->wait();
        delete thread_;
    }
    clearSecret();
}

void Session::clearSecret() {
    config_.password.fill(0);
    config_.password.clear();
}

void Session::start(QByteArray secret, QString fingerprint) {
    if (active()) return;
    stopping_ = false;
    retries_ = shortRuns_ = 0;
    config_.password = std::move(secret);
    config_.fingerprint = std::move(fingerprint);
    attempt();
}

void Session::stop() {
    restarting_ = false;
    stopping_ = true;
    retry_.stop();
    if (thread_) {
        thread_->requestInterruption();
        publish("正在断开");
    } else {
        clearSecret();
        publish("已断开");
    }
}

void Session::publish(QString state) {
    if (state != state_) {
        diagnostics_.prepend(QTime::currentTime().toString("HH:mm:ss  ") + state);
        if (diagnostics_.size() > 64) diagnostics_.removeLast();
    }
    state_ = std::move(state);
    if (changed) changed();
}

void Session::project() {
    visible_.name = profile_.label();
    selectInterface(visible_, profile_.interfaceName);
    if (visible_.ip.isEmpty()) visible_.ip = profile_.host;
}

void Session::setInterface(const QString &name) {
    profile_.interfaceName = name;
    project();
    if (changed) changed();
}

void Session::setTracked(const QSet<ProcessKey> &keys) {
    QMutexLocker lock(&mutex_);
    tracked_ = keys;
}

void Session::setInterval(int ms) {
    if (!validInterval(ms) || ms == profile_.intervalMs) return;
    if (!canSetInterval()) return;
    profile_.intervalMs = ms;
    if (!thread_) {
        if (changed) changed();
        return;
    }
    // The managed collector takes its period on startup. Keep credentials
    // in this session and wait for STOP and cleanup before launching again.
    restarting_ = stopping_ = true;
    thread_->requestInterruption();
    publish("正在切换采样周期 · " + intervalText(ms));
}

void Session::queueFrame() {
    QMutexLocker lock(&mutex_);
    latest_ = model_.device();
    if (queued_) ++coalesced_;
    latest_.coalesced = coalesced_;
    if (queued_) return;
    queued_ = true;
    QMetaObject::invokeMethod(this, &Session::receiveFrame, Qt::QueuedConnection);
}

void Session::receiveFrame() {
    {
        QMutexLocker lock(&mutex_);
        if (!queued_) return;
        queued_ = false;
        if (!thread_ || stopping_) return;
        visible_ = std::move(latest_);
    }
    project();
    publish(visible_.processHealth.disabled ? "在线 · 仅系统指标" :
            visible_.processesComplete ? "在线" : "在线 · 部分进程缺测");
}

void Session::attempt() {
    if (thread_ || stopping_) return;
    config_.intervalMs = profile_.intervalMs;
    frames_ = 0;
    coalesced_ = 0;
    launched_ = false;
    thread_ = QThread::create([this] {
        QString invalid;
        SshCallbacks callbacks;
        callbacks.launching = [this] { launched_ = true; };
        callbacks.streamLost = [this](const QString &reason) {
            if (!frames_) return;
            QMetaObject::invokeMethod(this, [this, reason] {
                if (!thread_ || stopping_ || !visible_.online) return;
                // Mark data stale immediately. The worker will append the
                // history gap exactly once after the bounded SSH teardown.
                visible_.online = visible_.processesComplete = false;
                publish("已失联 · " + reason);
            }, Qt::QueuedConnection);
        };
        callbacks.cancelled = [] { return QThread::currentThread()->isInterruptionRequested(); };
        callbacks.stage = [this](QString text) {
            QMetaObject::invokeMethod(this, [this, text] {
                if (thread_ && !stopping_) publish(text);
            }, Qt::QueuedConnection);
        };
        // Send only identities present in a validated snapshot of this boot.
        // The Linux side rechecks the PID and start tick before resolving exe.
        QSet<ProcessKey> requested;
        quint64 checkedSeq = 0;
        QByteArray previousPaths = "PATHS\n";
        callbacks.pathUpdate = [&]() -> QByteArray {
            const auto &device = model_.device();
            if (!device.online || !device.supportsPaths) return {};
            {
                QMutexLocker lock(&mutex_);
                if (checkedSeq == device.sequence && requested == tracked_) return {};
                requested = tracked_;
            }
            checkedSeq = device.sequence;
            QList<QByteArray> paths;
            if (!requested.isEmpty()) {
                for (const auto &p : device.processes) {
                    if (p.uncertain || p.exited || !requested.contains(p.key())) continue;
                    paths.append(QByteArray::number(p.pid) + ':' + QByteArray::number(p.started));
                    if (paths.size() == 16) break;
                }
            }
            std::sort(paths.begin(),paths.end());
            QByteArray update = "PATHS";
            for (const auto &entry : std::as_const(paths)) update += ' ' + entry;
            update += '\n';
            if (update == previousPaths) return {};
            previousPaths = update;
            return update;
        };
        callbacks.frame = [this, &invalid](QByteArray payload, QString arch) {
            const auto received = LiveModel::receiptTimeNs();
            {
                QMutexLocker lock(&mutex_);
                model_.setTracked(tracked_);
            }
            if (!model_.apply(payload, arch, {}, invalid, config_.intervalMs, received)) return false;
            if (rawFrame) rawFrame(payload, model_.device().deviceNs);
            ++frames_;
            queueFrame();
            return true;
        };
        result_ = transport(config_, callbacks);
        if (!invalid.isEmpty()) {
            result_.code = SshResult::Fatal;
            if (!result_.message.isEmpty()) result_.message += " · ";
            result_.message += invalid;
        }
        model_.disconnected();
    });
    connect(thread_, &QThread::finished, this, &Session::finished, Qt::QueuedConnection);
    thread_->start();
    publish("正在连接");
}

void Session::finished() {
    thread_->wait();
    thread_->deleteLater();
    thread_ = nullptr;
    if (frames_) {
        visible_ = model_.device();
        visible_.coalesced = coalesced_;
    }
    latest_ = {};
    queued_ = false;
    project();
    if (restarting_) {
        restarting_ = stopping_ = false;
        retries_ = shortRuns_ = 0;
        attempt();
        return;
    }
    if (stopping_ || result_.code == SshResult::Stopped) {
        clearSecret();
        publish(result_.message.contains("未确认") ? result_.message : QStringLiteral("已断开"));
        return;
    }
    if (result_.code == SshResult::UnknownHost) {
        verifying_ = true;
        publish("等待核对主机指纹");
        const bool trusted = verify && verify(result_.fingerprint);
        verifying_ = false;
        if (trusted && !stopping_) {
            config_.fingerprint = result_.fingerprint;
            attempt();
        } else {
            clearSecret();
            publish("未信任该主机");
        }
        return;
    }
    if (result_.code == SshResult::Retry && profile_.reconnect) {
        if (frames_ >= 3) retries_ = shortRuns_ = 0;
        else if (launched_) ++shortRuns_;
        if (shortRuns_ < 3) {
            const int seconds = std::min(1 << std::min(5, retries_), 30);
            ++retries_;
            retry_.start(seconds * 1000);
            publish(QString("%1 · %2 秒后重连（第 %3 次）").arg(result_.message).arg(seconds).arg(retries_));
            return;
        }
    }
    clearSecret();
    publish((shortRuns_ >= 3 ? QStringLiteral("采集器反复退出 · ") : QString()) + result_.message);
}

} // namespace monitor
