#include "ssh_transport.h"

#include <libssh2.h>
#include <libssh2_sftp.h>
#ifndef Q_OS_WIN
#include <poll.h>
#include <sys/socket.h>
#endif

#include <QCryptographicHash>
#include <QDeadlineTimer>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QNetworkProxy>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QTcpSocket>
#include <QTimer>
#include <QUuid>
#include <QtEndian>

#include <algorithm>
#include <cerrno>
#include <type_traits>
#include <utility>

namespace monitor {
namespace {

constexpr quint32 maxPayload = 16 * 1024 * 1024;

struct SshLibrary {
    int status = libssh2_init(0);
    ~SshLibrary() { if (!status) libssh2_exit(); }
};

[[noreturn]] void fail(SshResult::Code code, const QString& message) {
    throw SshResult{code, message, {}};
}

// Establish cleanup before uploading over SFTP. The shell owns this unique
// directory until the foreground collector (or pre-launch timeout) exits.
// Anchor file operations to its working directory, and refuse to clean a
// replacement directory or recurse into unexpected files.
QByteArray launchCommand(const QByteArray& directory, const SshConfig &config) {
    if (!validInterval(config.intervalMs))
        fail(SshResult::Fatal, "采样周期须为 500 ms、1 s、2 s 或 5 s");
    auto arguments = "--format protobuf --interval-ms " + QByteArray::number(config.intervalMs) +
                     " --count 0 --managed" + (config.systemOnly ? " --system-only" : "");
    if (config.watchPid) {
        static const QRegularExpression uuid(R"(\A[0-9a-f]{8}(?:-[0-9a-f]{4}){3}-[0-9a-f]{12}\z)");
        if (config.watchPid<1 || config.watchStart<0 || config.systemOnly ||
            !uuid.match(config.watchBoot).hasMatch())
            fail(SshResult::Fatal, "缺少有效的 Linux 启动标识或进程实例信息");
        arguments = "--watch " + QByteArray::number(config.watchPid) + ' ' +
                    QByteArray::number(config.watchStart) + ' ' + config.watchBoot.toLatin1();
    }
    auto body = QByteArrayLiteral(R"SH(
umask 077
export LC_ALL=C
d="%1"
f=./embwave-collector
os=$(uname -s) && arch=$(uname -m) || exit 71
bits=$(getconf LONG_BIT 2>/dev/null || echo unknown)
[ "$os" = Linux ] && [ "$bits" != 32 ] || exit 72
[ -r /proc/stat ] && [ -r /proc/meminfo ] || exit 73
command -v rm >/dev/null && command -v rmdir >/dev/null || exit 81
command -v timeout >/dev/null && command -v head >/dev/null || exit 75
command -v sha256sum >/dev/null || exit 76
mkdir -m 700 -- "$d" || exit 74
cd -P "$d" || exit 79
trap '[ "$d" -ef . ] && [ ! -L "$f" ] && rm -f -- "$f" && rmdir -- "$d" || exit 79' EXIT
trap 'exit 130' HUP INT TERM
printf 'EMBWAVE-M3 %s\n' "$arch"
start=$(timeout 45 head -n 1) || exit 75
[ "$start" != STOP ] || exit 0
[ "$d" -ef . ] && [ -f "$f" ] && [ ! -L "$f" ] || exit 80
hash=$(sha256sum < "$f") || exit 76
set -- $hash
[ "$start" = "START $1" ] || exit 77
chmod 700 -- "$f" || exit 78
"$f" %2
)SH");
    body.replace("%2", arguments);
    body.replace("%1", directory);
    body.replace("'", "'\\''");
    return "sh -c '" + body + "'";
}

QByteArray deploymentPath(QString base) {
    if (base.isEmpty()) base = "/tmp";
    static const QRegularExpression safe(R"(\A/[\p{L}\p{N}._ /+-]*\z)");
    if (base.size() > 1024 || !safe.match(base).hasMatch()
        || base.split('/').contains("..") || base.split('/').contains("."))
        fail(SshResult::Fatal, "临时目录须为绝对路径，不支持特殊符号或相对路径分量");
    while (base.endsWith('/')) base.chop(1);
    return base.toUtf8() + "/embwave-" + QUuid::createUuid().toByteArray(QUuid::Id128);
}

} // namespace

namespace ssh_detail {

Deployment deployment(const SshConfig& config) {
    const auto directory = deploymentPath(config.remoteDir);
    return {directory, launchCommand(directory, config)};
}

SshResult sftpFailure(unsigned long status, const QString& fallback) {
    auto code = SshResult::Fatal;
    QString reason;
    switch (status) {
    case LIBSSH2_FX_NO_CONNECTION: case LIBSSH2_FX_CONNECTION_LOST:
        code = SshResult::Retry;
        reason = "SFTP 连接中断，请检查网络和设备状态";
        break;
    case LIBSSH2_FX_NO_SPACE_ON_FILESYSTEM: case LIBSSH2_FX_QUOTA_EXCEEDED:
        reason = "临时目录空间不足或配额已满，请释放空间或更换目录";
        break;
    case LIBSSH2_FX_PERMISSION_DENIED: case LIBSSH2_FX_WRITE_PROTECT:
        reason = "SFTP 无写入权限，请选择可写的临时目录";
        break;
    case LIBSSH2_FX_NO_SUCH_FILE: case LIBSSH2_FX_NO_SUCH_PATH:
        reason = "SFTP 找不到临时目录，请检查 SFTP 与 SSH 的路径映射";
        break;
    case LIBSSH2_FX_OP_UNSUPPORTED:
        reason = "服务器不支持该 SFTP 操作，请检查 SSH 子系统配置";
        break;
    default:
        // OpenSSH SFTP v3 may return only FX_FAILURE for a full disk.
        reason = fallback;
    }
    return {code, reason + QString(" (SFTP %1)").arg(status), {}};
}

SshResult remoteFailure(int status, QByteArrayView diagnostics, bool partialFrame) {
    QString reason;
    switch (status) {
    case 71: reason = "设备缺少 uname，无法识别架构"; break;
    case 72: reason = "当前采集器仅支持 64 位 Linux"; break;
    case 73: reason = "请检查设备的 /proc/stat 和 /proc/meminfo 读取权限"; break;
    case 74: reason = "创建临时目录失败，请检查路径、写权限和剩余空间"; break;
    case 75: reason = "等待上传超时或失败，请检查网络以及设备上的 timeout 和 head"; break;
    case 76: reason = "无法校验上传文件，请检查设备的 sha256sum"; break;
    case 77: reason = "采集器 SHA-256 校验不匹配，请检查文件后重新部署"; break;
    case 78: case 126: reason = "采集器无法执行，请检查临时目录权限或 noexec 限制"; break;
    case 79: reason = "未确认远端清理，请检查临时目录权限和残留文件"; break;
    case 80: reason = "临时目录或采集器文件异常，请检查部署路径"; break;
    case 81: reason = "缺少清理命令 rm 或 rmdir，请检查设备环境"; break;
    case 2: reason = "采集器不支持当前启动参数，请更新程序"; break;
    default:
        if (diagnostics.contains("GLIBC") || diagnostics.contains("shared libraries"))
            reason = "运行库不兼容，请检查系统加载器、glibc 和 libstdc++ 版本";
        else if (status == 127)
            reason = "采集器无法启动，请检查系统加载器、libstdc++ 和 glibc 版本";
        else if (diagnostics.contains("heartbeat timeout"))
            return {SshResult::Retry, "采集器心跳超时，请检查网络或主机休眠状态", {}};
        else if (diagnostics.contains("output timeout"))
            return {SshResult::Retry, "采集器输出超时，请检查网络或降低采样频率", {}};
        else {
            const auto detail = partialFrame ? "采集帧传输中断" : "远端采集器退出";
            const auto message = QString("%1（退出码 %2），请检查网络和采集器状态").arg(detail).arg(status);
            return {SshResult::Retry, message, {}};
        }
    }
    return {SshResult::Fatal, reason, {}};
}

QByteArray takeFrame(QByteArray& input) {
    if (input.size() < 4) return {};
    const auto size = qFromBigEndian<quint32>(input.constData());
    if (!size || size > maxPayload)
        fail(SshResult::Fatal, "无效的采集帧长度，请检查启动脚本或协议版本");
    if (input.size() < 4 + size) return {};
    auto payload = input.mid(4, size);
    input.remove(0, 4 + size);
    return payload;
}

} // namespace ssh_detail

namespace {

bool transient(int code) {
    switch (code) {
    case LIBSSH2_ERROR_TIMEOUT:
    case LIBSSH2_ERROR_SOCKET_TIMEOUT:
    case LIBSSH2_ERROR_SOCKET_SEND:
    case LIBSSH2_ERROR_SOCKET_RECV:
    case LIBSSH2_ERROR_SOCKET_DISCONNECT:
    case LIBSSH2_ERROR_BANNER_RECV:
    case LIBSSH2_ERROR_BANNER_SEND:
        return true;
    default: return false;
    }
}

class Attempt {
    const SshConfig& config_;
    const SshCallbacks& callbacks_;
    QTcpSocket socket_;
    LIBSSH2_SESSION* session_ = nullptr;
    LIBSSH2_CHANNEL* channel_ = nullptr;
    LIBSSH2_SFTP* sftp_ = nullptr;
    LIBSSH2_SFTP_HANDLE* file_ = nullptr;
    bool running_ = false, closing_ = false;
    QString stage_ = "检查连接配置";
    QDeadlineTimer deadline_;
    QByteArray diagnostics_;

    bool cancelled() const {
        return callbacks_.cancelled && callbacks_.cancelled();
    }
    void check() const {
        if (!closing_ && cancelled()) fail(SshResult::Stopped, "已断开");
        if (deadline_.hasExpired()) fail(SshResult::Retry, "超时，请检查网络和设备负载");
    }
    void stage(const QString& name, int ms) {
        stage_ = name;
        deadline_.setRemainingTime(ms);
        check();
        if (callbacks_.stage) callbacks_.stage(stage_);
    }
    libssh2_socket_t fd() const {
        return static_cast<libssh2_socket_t>(socket_.socketDescriptor());
    }

    // Qt owns the TCP descriptor. Once connected, only libssh2 reads/writes
    // it. This thread does not run the Qt network event loop during SSH I/O.
    void connectSocket() {
        stage("连接 SSH", 5000);
        QEventLoop loop;
        QTimer tick;
        QObject::connect(&socket_, &QTcpSocket::connected, &loop, &QEventLoop::quit);
        QObject::connect(&socket_, &QTcpSocket::errorOccurred, &loop, &QEventLoop::quit);
        QObject::connect(&tick, &QTimer::timeout, &loop, [&] {
            if (cancelled() || deadline_.hasExpired()) loop.quit();
        });
        tick.start(50);
        socket_.setProxy(QNetworkProxy::NoProxy);
        socket_.connectToHost(config_.host, config_.port, QIODevice::ReadWrite | QIODevice::Unbuffered);
        if (socket_.state() == QAbstractSocket::ConnectingState
            || socket_.state() == QAbstractSocket::HostLookupState)
            loop.exec();
        check();
        if (socket_.state() != QAbstractSocket::ConnectedState)
            fail(SshResult::Retry, "SSH 连接失败，请检查主机、端口及网络");
        socket_.setSocketOption(QAbstractSocket::LowDelayOption, 1);
    }

    void waitSocket() {
        check();
        const int directions = libssh2_session_block_directions(session_);
        const int ms = static_cast<int>(std::clamp<qint64>(deadline_.remainingTime(), 1, 75));
        short events = 0;
        if (directions & LIBSSH2_SESSION_BLOCK_OUTBOUND) events |= POLLOUT;
        if (!events || (directions & LIBSSH2_SESSION_BLOCK_INBOUND)) events |= POLLIN;
#ifdef Q_OS_WIN
        fd_set readers, writers, errors;
        FD_ZERO(&readers);
        FD_ZERO(&writers);
        FD_ZERO(&errors);
        const auto handle = fd();
        if (events & POLLIN) FD_SET(handle, &readers);
        if (events & POLLOUT) FD_SET(handle, &writers);
        FD_SET(handle, &errors);
        timeval delay{0, ms * 1000};
        const int rc = ::select(0, &readers, &writers, &errors, &delay);
        if (rc < 0 && WSAGetLastError() == WSAEINTR) return;
        if (rc < 0 || FD_ISSET(handle, &errors))
            fail(SshResult::Retry, "SSH 通道中断，请检查网络和设备状态");
#else
        pollfd item{fd(), events, 0};
        const int rc = ::poll(&item, 1, ms);
        if (rc < 0 && errno == EINTR) return;
        if (rc < 0 || (item.revents & (POLLNVAL | POLLERR)) ||
            ((item.revents & POLLHUP) && !(item.revents & POLLIN)))
            fail(SshResult::Retry, "SSH 通道中断，请检查网络和设备状态");
#endif
    }

    // Retry the same operation and arguments on EAGAIN. A slow trickle of
    // bytes does not postpone the deadline for completing a stage or frame.
    template<class F>
    auto request(F action, const char* error, SshResult::Code otherwise = SshResult::Fatal) {
        for (;;) {
            check();
            auto value = action();
            int code;
            if constexpr (std::is_pointer_v<decltype(value)>) {
                if (value) return value;
                code = libssh2_session_last_errno(session_);
            } else {
                if (value >= 0) return value;
                code = static_cast<int>(value);
            }
            if (code != LIBSSH2_ERROR_EAGAIN) {
                if (code == LIBSSH2_ERROR_SFTP_PROTOCOL && sftp_)
                    throw ssh_detail::sftpFailure(libssh2_sftp_last_error(sftp_), QString::fromUtf8(error));
                if (transient(code))
                    fail(SshResult::Retry, QString("SSH 通道中断，请检查网络和设备状态 (SSH %1)").arg(code));
                fail(otherwise, QStringLiteral("%1 (SSH %2)").arg(QString::fromUtf8(error)).arg(code));
            }
            waitSocket();
        }
    }

    void authenticate() {
        stage("核对主机身份", 5000);
        session_ = libssh2_session_init();
        if (!session_) fail(SshResult::Fatal, "无法创建 SSH 会话");
        libssh2_session_set_blocking(session_, 0);
        constexpr auto algorithms = "ssh-ed25519,ecdsa-sha2-nistp256,ecdsa-sha2-nistp384,"
                                    "ecdsa-sha2-nistp521,rsa-sha2-512,rsa-sha2-256";
        if (libssh2_session_method_pref(session_, LIBSSH2_METHOD_HOSTKEY, algorithms))
            fail(SshResult::Fatal, "本机 SSH 库不支持可用的主机密钥算法");
        request([&] { return libssh2_session_handshake(session_, fd()); }, "SSH 握手失败");
        size_t size = 0;
        int type = 0;
        const auto* key = libssh2_session_hostkey(session_, &size, &type);
        if (!key || !size) fail(SshResult::Fatal, "SSH 未提供主机密钥");
        const auto hash = QCryptographicHash::hash(QByteArrayView(key, qsizetype(size)), QCryptographicHash::Sha256);
        const auto fingerprint = "SHA256:" + QString::fromLatin1(hash.toBase64(QByteArray::OmitTrailingEquals));
        if (config_.fingerprint.isEmpty())
            throw SshResult{SshResult::UnknownHost, "首次连接，请核对主机指纹", fingerprint};
        if (config_.fingerprint != fingerprint)
            throw SshResult{SshResult::KeyChanged, "主机密钥已变更，已停止认证和重连", fingerprint};

        stage("SSH 认证", 8000);
        const auto user = config_.user.toUtf8();
        const auto& secret = config_.password;
        if (config_.privateKey.isEmpty()) {
            request([&] {
                return libssh2_userauth_password_ex(session_, user.constData(), unsigned(user.size()),
                    secret.constData(), unsigned(secret.size()), nullptr);
            }, "SSH 密码认证失败，请检查用户名、密码和认证方式");
        } else {
            QFile privateKey(config_.privateKey);
            if (!privateKey.open(QIODevice::ReadOnly) || privateKey.size() <= 0 || privateKey.size() > 1024*1024)
                fail(SshResult::Fatal, "无法读取 SSH 私钥，请检查文件路径及权限");
            auto data = privateKey.readAll();
            const auto erase = qScopeGuard([&] { data.fill('\0'); });
            request([&] {
                return libssh2_userauth_publickey_frommemory(session_, user.constData(), user.size(),
                    nullptr, 0, data.constData(), data.size(), secret.isEmpty() ? nullptr : secret.constData());
            }, "SSH 私钥认证失败，请检查私钥、口令及主机授权");
        }
    }

    void send(const QByteArray& data) {
        for (qsizetype sent = 0; sent < data.size();) {
            const auto n = request([&] {
                return libssh2_channel_write(channel_, data.constData() + sent, data.size() - sent);
            }, "SSH 控制通道中断", SshResult::Retry);
            if (n == 0) waitSocket();
            sent += n;
        }
    }

    // Drain stderr independently. Never reflect untrusted output (which may
    // also contain login script diagnostics) into a message or log.
    bool receive(QByteArray& data) {
        check();
        char buffer[32768];
        const auto n = libssh2_channel_read(channel_, buffer, sizeof buffer);
        if (n > 0) data.append(buffer, n);
        const auto err = libssh2_channel_read_stderr(channel_, buffer, sizeof buffer);
        if (err > 0 && diagnostics_.size() < 8192)
            diagnostics_.append(buffer, std::min<qsizetype>(err, 8192 - diagnostics_.size()));
        if ((n < 0 && n != LIBSSH2_ERROR_EAGAIN) || (err < 0 && err != LIBSSH2_ERROR_EAGAIN))
            fail(SshResult::Retry, "SSH 读取中断，请检查网络和设备状态");
        if (n > 0 || err > 0) return true;
        if (libssh2_channel_eof(channel_)) return false;
        waitSocket();
        return true;
    }

    int closeChannel() {
        request([&] { return libssh2_channel_close(channel_); }, "远端通道关闭", SshResult::Retry);
        // EOF only ends the data stream. The shell's exit status (including
        // any cleanup failure) can follow it in a later SSH packet.
        request([&] { return libssh2_channel_wait_closed(channel_); }, "等待远端退出失败", SshResult::Retry);
        const int code = libssh2_channel_get_exit_status(channel_);
        request([&] {
            const int rc = libssh2_channel_free(channel_);
            if (rc != LIBSSH2_ERROR_EAGAIN) channel_ = nullptr;
            return rc;
        }, "释放执行通道失败", SshResult::Retry);
        running_ = false;
        return code;
    }

    [[noreturn]] void remoteExit(bool partialFrame = false) {
        throw ssh_detail::remoteFailure(closeChannel(), diagnostics_, partialFrame);
    }

    QString probe(const QByteArray& command) {
        stage("探测设备环境", 5000);
        channel_ = request([&] { return libssh2_channel_open_session(session_); }, "无法创建 SSH 执行通道");
        request([&] { return libssh2_channel_exec(channel_, command.constData()); }, "远端不允许前台执行");
        running_ = true;
        QByteArray greeting;
        while (!greeting.contains('\n')) {
            if (!receive(greeting)) remoteExit();
            if (greeting.size() > 128) fail(SshResult::Fatal, "SSH 标准输出有额外内容，请检查登录脚本");
        }
        if (greeting == "EMBWAVE-M3 aarch64\n" || greeting == "EMBWAVE-M3 arm64\n") return "aarch64";
        if (greeting == "EMBWAVE-M3 x86_64\n" || greeting == "EMBWAVE-M3 amd64\n") return "x86_64";
        fail(SshResult::Fatal, "请确认设备为 x86_64 或 ARM64，并检查登录脚本是否输出额外文本");
    }

    void finishUpload() {
        // Only EAGAIN permits a second call on the same libssh2 resource.
        // In particular a failed remote close may already have freed it.
        if (file_) {
            request([&] {
                const int rc = libssh2_sftp_close_handle(file_);
                if (rc != LIBSSH2_ERROR_EAGAIN) file_ = nullptr;
                return rc;
            }, "无法完成 SFTP 写入，请检查磁盘空间、配额和权限");
        }
        if (sftp_) {
            request([&] {
                const int rc = libssh2_sftp_shutdown(sftp_);
                if (rc != LIBSSH2_ERROR_EAGAIN) sftp_ = nullptr;
                return rc;
            }, "SFTP 通道关闭失败");
        }
    }

    void deploy(const QByteArray& directory, const QString& arch) {
        stage("部署采集器 · " + arch, 30000);
        const bool arm = arch == "aarch64";
        const QString relative = arm ? "linux-arm64/embwave-collector" : "linux-x86_64/embwave-collector";
        QFile image(QDir(config_.binaryRoot).filePath(relative));
        if (config_.binaryRoot.isEmpty() || !image.open(QIODevice::ReadOnly) || image.size() > 32*1024*1024)
            fail(SshResult::Fatal, "无法读取本地采集器 " + relative);
        const auto bytes = image.readAll();
        if (bytes.size() < 64 || bytes.size() != image.size() || !bytes.startsWith("\177ELF\2\1") ||
            qFromLittleEndian<quint16>(bytes.constData() + 18) != (arm ? 183 : 62))
            fail(SshResult::Fatal, "采集器文件损坏或 CPU 架构不匹配");
        const auto hash = QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex();
        sftp_ = request([&] { return libssh2_sftp_init(session_); }, "SFTP 不可用，请检查 SSH 子系统配置");
        const auto path = directory + "/embwave-collector";
        file_ = request([&] {
            return libssh2_sftp_open(sftp_, path.constData(),
                LIBSSH2_FXF_WRITE | LIBSSH2_FXF_CREAT | LIBSSH2_FXF_EXCL, 0600);
        }, "创建采集器文件失败，请检查 SFTP 目录、写权限和剩余空间");
        for (qsizetype pos = 0; pos < bytes.size();) {
            auto n = request([&] {
                return libssh2_sftp_write(file_, bytes.constData() + pos,
                    std::min<qsizetype>(bytes.size() - pos, 65536));
            }, "SFTP 写入失败，请检查可用空间");
            if (!n) waitSocket();
            pos += n;
        }
        finishUpload();
        stage("校验并启动采集器 · " + arch, 5000);
        if (callbacks_.launching) callbacks_.launching();
        send("START " + hash + "\n");
        if (config_.watchPid) stage("解析进程变量",15000);
    }

    void stream(const QString& arch) {
        QDeadlineTimer heartbeat(2000);
        QByteArray input;
        for (;;) {
            check();
            if (heartbeat.hasExpired()) {
                send("PING\n");
                heartbeat.setRemainingTime(2000);
            }
            if (!config_.systemOnly && callbacks_.pathUpdate) {
                const auto update = callbacks_.pathUpdate();
                if (!update.isEmpty()) send(update);
            }
            if (!receive(input)) remoteExit(!input.isEmpty());
            while (input.size() >= 4) {
                auto frame = ssh_detail::takeFrame(input);
                if (frame.isEmpty()) break;
                check();
                if (!callbacks_.frame(std::move(frame), arch))
                    fail(SshResult::Fatal, "采集快照校验失败，请检查协议版本和设备身份");
                stage_ = config_.watchPid ? QStringLiteral("接收变量波形") : QStringLiteral("接收采集快照");
                deadline_.setRemainingTime(std::max(6000, config_.intervalMs * 2 + 1000));
            }
        }
    }

    void finish(SshResult& result) {
        closing_ = true;
        deadline_.setRemainingTime(1500);
        finishUpload();
        if (channel_) {
            if (running_ && !libssh2_channel_eof(channel_)) {
                send("STOP\n");
                request([&] { return libssh2_channel_send_eof(channel_); }, "关闭控制通道失败");
                QByteArray discard;
                while (receive(discard)) discard.clear();
            }
            const int status = closeChannel();
            if (status == 79)
                result.message += "，" + ssh_detail::remoteFailure(status, {}, false).message;
        }
        if (session_)
            request([&] { return libssh2_session_disconnect(session_, "EmbWave"); }, "SSH 关闭失败");
    }

public:
    Attempt(const SshConfig& config, const SshCallbacks& callbacks)
        : config_(config), callbacks_(callbacks) {}

    ~Attempt() {
        if (!session_) return;
        // Never let cleanup wait indefinitely for a disconnected peer.
        if (socket_.socketDescriptor() != -1) {
#ifdef Q_OS_WIN
            ::shutdown(fd(), SD_BOTH);
#else
            ::shutdown(fd(), SHUT_RDWR);
#endif
        }
        libssh2_session_free(session_);
    }

    SshResult run() {
        try {
            if (config_.host.isEmpty() || !config_.port || config_.user.isEmpty() || !callbacks_.frame)
                fail(SshResult::Fatal, "请填写有效的 SSH 主机、端口和用户名");
            const auto plan = ssh_detail::deployment(config_);
            connectSocket();
            authenticate();
            const auto arch = probe(plan.command);
            deploy(plan.directory, arch);
            stream(arch);
        } catch (SshResult& result) {
            if (result.code == SshResult::Fatal || result.code == SshResult::Retry)
                result.message = stage_ + " · " + result.message;
            if (running_ && result.code == SshResult::Retry && callbacks_.streamLost)
                callbacks_.streamLost(result.message);
            try {
                finish(result);
            } catch (const SshResult& cleanup) {
                if (running_) result.message += "，未确认远端清理（" + cleanup.message + "）";
            }
            return result;
        }
        return {SshResult::Stopped, "已断开", {}};
    }
};

} // namespace

SshResult runSsh(const SshConfig& config, const SshCallbacks& callbacks) {
    // Construct exactly once even when multiple device workers start together.
    static const SshLibrary library;
    if (library.status) return {SshResult::Fatal, "SSH 库初始化失败", {}};
    return Attempt(config, callbacks).run();
}

} // namespace monitor
