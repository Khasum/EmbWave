#pragma once

#include "live_model.h"
#include "ssh_transport.h"
#include <QObject>
#include <QMutex>
#include <QTimer>
#include <QThread>

class QWidget;

namespace monitor {

struct Profile {
    QString host, user, alias, privateKey, remoteDir, interfaceName;
    quint16 port = 22;
    bool reconnect = true;
    int intervalMs = 1000;
    bool operator==(const Profile&) const = default;
    QString address() const {
        if (port == 22) return host;
        return host.contains(':') ? endpoint() : host + ":" + QString::number(port);
    }
    QString label() const { return alias.isEmpty() ? address() : alias; }
    QString endpoint() const { return QString("[%1]:%2").arg(host.toLower()).arg(port); }
};

// One SSH worker and one session-local history per device. All public calls
// and UI callbacks run on the GUI thread.
class Session final : public QObject {
public:
    explicit Session(Profile profile, QObject* parent = nullptr);
    ~Session() override;
    void start(QByteArray secret, QString fingerprint);
    void stop();
    void setInterface(const QString &name);
    void setInterval(int ms);
    void setTracked(const QSet<ProcessKey> &keys);
    void openWatch(QWidget *parent,const Process &target);
    bool debugConfig(const ProcessKey &key, SshConfig &out) const;
    bool active() const { return thread_ || retry_.isActive() || verifying_; }
    bool canSetInterval() const { return !active() || (thread_ && !stopping_ && visible_.online); }
    const Device& device() const { return visible_; }
    const Profile& profile() const { return profile_; }
    const QString& state() const { return state_; }
    const QStringList& diagnostics() const { return diagnostics_; }
    std::function<void()> changed;
    // Called on the SSH worker after a snapshot passed LiveModel validation.
    // Consumers must enqueue quickly and must not touch Qt widgets here.
    std::function<void(const QByteArray&,quint64)> rawFrame;
    std::function<bool(const QString&)> verify;
    std::function<SshResult(const SshConfig&,const SshCallbacks&)> transport = runSsh;

private:
    void attempt();
    void finished();
    void publish(QString state);
    void queueFrame();
    void receiveFrame();
    void project();
    void clearSecret();
    Profile profile_;
    SshConfig config_;
    LiveModel model_;
    Device visible_;
    QThread* thread_ = nullptr;
    QTimer retry_;
    QString state_ = "未连接";
    bool stopping_ = false, verifying_ = false, restarting_ = false;
    QStringList diagnostics_;
    int retries_ = 0, shortRuns_ = 0;
    QMutex mutex_;
    QSet<ProcessKey> tracked_;
    Device latest_;
    bool queued_ = false;
    quint64 coalesced_ = 0;
    SshResult result_{};
    int frames_ = 0;
    bool launched_ = false;
};

} // namespace monitor
