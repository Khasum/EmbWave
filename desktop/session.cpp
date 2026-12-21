#include "session.h"

#include <QCoreApplication>
#include <QDir>
#include <QMutexLocker>
#include <algorithm>
#include <utility>

namespace monitor {

Session::Session(Profile profile, QObject* parent)
    : QObject(parent), profile_(std::move(profile)), visible_(model_.device()) {
    visible_.name = profile_.label();
    visible_.ip = profile_.host;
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
    state_ = std::move(state);
    if (changed) changed();
}

void Session::queueFrame() {
    QMutexLocker lock(&mutex_);
    latest_ = model_.device();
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
    visible_.name = profile_.label();
    if (visible_.ip.isEmpty()) visible_.ip = profile_.host;
    publish(visible_.processesComplete ? "在线" : "在线 · 部分进程缺测");
}

void Session::attempt() {
    if (thread_ || stopping_) return;
    frames_ = 0;
    launched_ = false;
    thread_ = QThread::create([this] {
        QString invalid;
        SshCallbacks callbacks;
        callbacks.launching = [this] { launched_ = true; };
        callbacks.cancelled = [] { return QThread::currentThread()->isInterruptionRequested(); };
        callbacks.stage = [this](QString text) {
            QMetaObject::invokeMethod(this, [this, text] {
                if (thread_ && !stopping_) publish(text);
            }, Qt::QueuedConnection);
        };
        callbacks.frame = [this, &invalid](QByteArray payload, QString arch) {
            if (!model_.apply(payload, arch, profile_.interfaceName, invalid)) return false;
            ++frames_;
            queueFrame();
            return true;
        };
        result_ = transport(config_, callbacks);
        if (!invalid.isEmpty()) result_ = {SshResult::Fatal, invalid, {}};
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
    visible_ = model_.device();
    visible_.name = profile_.label();
    if (visible_.ip.isEmpty()) visible_.ip = profile_.host;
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
