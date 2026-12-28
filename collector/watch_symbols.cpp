#include "watch_symbols.h"
#include "sampler.h"

#include <elf.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <utility>

namespace embwave::watch {
namespace {

struct File {
    int fd;
    ~File() { if (fd >= 0) close(fd); }
};

std::string fileName(int fd) {
    std::array<char,4096> path{};
    const auto ref = "/proc/self/fd/" + std::to_string(fd);
    const auto n = readlink(ref.c_str(), path.data(), path.size());
    return n <= 0 || size_t(n) == path.size() ? std::string{} : std::string(path.data(), n);
}

// No eBPF program, attach attempt, or permission changes. An accessible
// kernel configuration is a capability hint, not proof of attach rights.
std::string probeStatus() {
    bool uprobes = false, events = false, bpf = false, syscall = false, known = false;
    struct utsname host{};
    FILE *fp = nullptr;
    bool pipe = false;
    if (!uname(&host)) {
        const auto path = std::string("/boot/config-") + host.release;
        fp = fopen(path.c_str(), "re");
    }
    if (!fp && !access("/proc/config.gz",R_OK)) {
        // No paths or environment-provided command names enter this string.
        fp = popen("/bin/gzip -cd /proc/config.gz 2>/dev/null", "re");
        pipe = fp != nullptr;
    }
    if (fp) {
        char line[512];
        while (fgets(line, sizeof line, fp)) {
            const std::string_view row(line);
            if (row == "CONFIG_UPROBES=y\n") uprobes = true;
            if (row == "CONFIG_UPROBE_EVENTS=y\n") events = true;
            if (row == "CONFIG_BPF_EVENTS=y\n") bpf = true;
            if (row == "CONFIG_BPF_SYSCALL=y\n") syscall = true;
            if (events || row == "# CONFIG_UPROBE_EVENTS is not set\n") known = true;
        }
        if (ferror(fp) || !feof(fp)) known = false;
        if ((pipe ? pclose(fp) : fclose(fp)) != 0) known = false;
    }
    if (known) {
        if (!events) return "未启用 CONFIG_UPROBE_EVENTS，Uprobe 事件后端不可用";
        if (!uprobes || !bpf || !syscall) return "内核已启用 Uprobe 事件，所需 eBPF 配置不完整";
        return "内核已启用 Uprobe 和 eBPF 事件，尚未验证挂载权限";
    }
    if (!access("/sys/bus/event_source/devices/uprobe/type",R_OK))
        return "已检测到 Uprobe PMU，eBPF 配置和挂载权限未验证";
    return "无法确认 Uprobe 配置及挂载权限";
}

const std::string &probeNote() {
    static const auto note = probeStatus();
    return note;
}

struct Resolution {
    ElfIdentity image;
    Catalog catalog;
    std::string exe, debug, note, code;

    std::string metadata() const {
        return ",\"buildId\":" + jsonString(image.buildId) +
            ",\"exe\":" + jsonString(exe) +
            ",\"debugFile\":" + jsonString(debug) +
            ",\"embedded\":" + (image.embedded ? "true" : "false") +
            ",\"arch\":" + jsonString(image.machine == EM_AARCH64 ? "aarch64" : "x86_64") +
            ",\"probeNote\":" + jsonString(probeNote()) +
            ",\"symbolCode\":" + jsonString(code) +
            ",\"symbolNote\":" + jsonString(note);
    }

    void parse(int exeFd, int debugFd) {
        try {
            catalog = discover(exeFd,debugFd);
            code = "ok";
        } catch (const NoStaticVariables &e) {
            code = "no_variables";
            note = e.what();
        } catch (const std::runtime_error &e) {
            code = "invalid";
            note = e.what();
        }
    }
};

// GNU debuglink uses the standard reflected CRC-32 of the entire sidecar.
uint32_t checksum(int fd, off_t size) {
    static const auto table = [] {
        std::array<uint32_t,256> t{};
        for (unsigned i = 0; i < t.size(); ++i) {
            uint32_t c = i;
            for (int j=0; j<8; ++j) c = (c >> 1) ^ ((c & 1) ? 0xedb88320u : 0);
            t[i] = c;
        }
        return t;
    }();
    uint32_t crc = ~uint32_t(0);
    std::array<unsigned char,32768> buf{};
    for (off_t off = 0; off < size;) {
        const auto n = pread(fd,buf.data(),std::min<off_t>(size-off,buf.size()),off);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) throw std::runtime_error("无法读取外部调试文件");
        for (ssize_t i=0; i<n; ++i) crc = table[(crc ^ buf[i]) & 255] ^ (crc >> 8);
        off += n;
    }
    return ~crc;
}

// Only absolute paths derived from an open executable, an approved cache
// name, or the distribution's debug root. Never follow symlink components.
int openSidecar(const std::string &path) {
    if (path.empty() || path.front() != '/' || path.size() >= 4096) return -1;
    File dir{open("/",O_PATH | O_DIRECTORY | O_CLOEXEC)};
    for (size_t at=1; dir.fd>=0 && at < path.size();) {
        const auto next = path.find('/',at);
        const auto name = path.substr(at,next-at);
        if (name.empty() || name == "." || name == "..") return -1;
        if (next == path.npos)
            return openat(dir.fd,name.c_str(),O_PATH | O_CLOEXEC | O_NOFOLLOW);
        const int child = openat(dir.fd,name.c_str(),O_PATH | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        close(dir.fd);
        dir.fd = child;
        at = next+1;
    }
    return -1;
}

bool unchanged(const struct stat &st, int fd) {
    struct stat now{};
    return !fstat(fd,&now) && st.st_dev == now.st_dev && st.st_ino == now.st_ino &&
           st.st_size == now.st_size && st.st_ctim.tv_sec == now.st_ctim.tv_sec &&
           st.st_ctim.tv_nsec == now.st_ctim.tv_nsec;
}

Resolution resolve(int exeFd,int *symbols=nullptr) {
    Resolution r;
    r.image = identifyElf(exeFd);
    r.exe = fileName(exeFd);
    const auto &id = r.image.buildId;
    const auto &link = r.image.debugLink;
    if (r.image.embedded) {
        r.note = "主程序内嵌 DWARF";
        if (symbols) {
            *symbols=fcntl(exeFd,F_DUPFD_CLOEXEC,3);
            return r;
        }
        r.parse(exeFd,exeFd);
        // An unsupported compressed section can still have a matching,
        // uncompressed sidecar. Keep the specific error if none exists.
        if (r.code != "invalid") return r;
    } else {
        r.code = "missing";
        r.note = "缺少匹配的 DWARF 调试信息，请指定同一构建的调试文件或保留 -g 构建产物。";
    }
    if (id.empty() && link.empty()) {
        if (!r.image.embedded)
            r.note = "主程序缺少 DWARF、Build ID 和 .gnu_debuglink，无法验证外部调试文件。";
        return r;
    }

    std::vector<std::string> paths;
    if (!r.exe.empty() && r.exe.front() == '/') {
        const auto slash = r.exe.rfind('/');
        const auto dir = r.exe.substr(0,slash+1);
        const auto file = link.empty() ? r.exe.substr(slash+1)+".debug" : link;
        paths.push_back(dir + file);
        paths.push_back(dir + ".debug/" + file);
        paths.push_back("/usr/lib/debug" + dir + file);
    }
    std::string cache;
    if (!id.empty()) {
        paths.push_back("/usr/lib/debug/.build-id/" + id.substr(0,2) + "/" + id.substr(2) + ".debug");
        const char *home = std::getenv("HOME");
        if (home && *home == '/') {
            cache = std::string(home) + "/.cache/embwave/symbols/" + id + ".debug";
            paths.push_back(cache);
        }
    }
    for (const auto &path : paths) {
        File candidate{openSidecar(path)};
        if (candidate.fd < 0) continue;
        struct stat st{};
        if (fstat(candidate.fd,&st) || !S_ISREG(st.st_mode) ||
            (st.st_uid != geteuid() && st.st_uid != 0) || (st.st_mode & S_IWOTH) ||
            (path == cache && (st.st_uid != geteuid() || (st.st_mode & S_IWGRP)))) {
            r.code = "invalid";
            r.note = "外部调试文件类型、属主或写权限不安全";
            continue;
        }
        if (st.st_size <= 0 || st.st_size > 128 * 1024 * 1024) {
            r.code = "invalid";
            r.note = "外部调试文件为空或超过 128 MiB 限制";
            continue;
        }
        // Open only the pinned regular file, never a device, FIFO or a
        // different name installed while we validated the candidate.
        const auto pinned = "/proc/self/fd/" + std::to_string(candidate.fd);
        File file{open(pinned.c_str(), O_RDONLY | O_CLOEXEC)};
        if (file.fd < 0) {
            r.code = "invalid";
            r.note = "当前账户无法读取外部调试文件";
            continue;
        }
        try {
            const auto side = identifyElf(file.fd);
            if (side.machine != r.image.machine || side.type != r.image.type ||
                (!id.empty() && side.buildId != id)) {
                r.code = "mismatch";
                r.note = "外部调试文件的 Build ID、架构或 ELF 类型与运行映像不匹配";
                continue;
            }
            if (!link.empty() && checksum(file.fd,st.st_size) != r.image.debugCrc) {
                r.code = "mismatch";
                r.note = "外部调试文件与主程序 .gnu_debuglink 的 CRC 校验不匹配";
                continue;
            }
            if (!side.embedded) {
                r.code = "missing";
                r.note = "匹配文件本身缺少 DWARF 调试信息";
                continue;
            }
            r.note = id.empty() ? "已匹配外部 DWARF（仅 Debuglink CRC）" :
                    link.empty() ? "已匹配外部 DWARF（Build ID）" :
                                   "已匹配外部 DWARF（Build ID 和 Debuglink CRC）";
            if (!symbols) {
                r.parse(exeFd,file.fd);
                if (r.code == "invalid") continue;
            }
            if (!unchanged(st,file.fd)) {
                r.catalog = {};
                throw std::runtime_error("解析期间外部调试文件发生变化，请重新选择");
            }
            r.debug = path;
            if (symbols) *symbols=fcntl(file.fd,F_DUPFD_CLOEXEC,3);
            return r;
        } catch (const std::runtime_error &e) {
            r.code = "invalid";
            r.note = e.what();
        }
    }
    return r;
}

bool matches(int dir, std::string_view ticks) {
    File stat{openat(dir,"stat",O_RDONLY | O_CLOEXEC)};
    std::array<char,4096> text{};
    const auto n = read(stat.fd,text.data(),text.size());
    if (n <= 0) return false;
    std::string_view line(text.data(),size_t(n));
    const auto end = line.rfind(')');
    if (end == line.npos || line.size()-end < 4 || line[end+2]=='Z' || line[end+2]=='X') return false;
    line.remove_prefix(end+2);
    for (int field=3; field<22; ++field) {
        const auto pos = line.find(' ');
        if (pos == line.npos) return false;
        line.remove_prefix(pos+1);
    }
    return line.substr(0,line.find(' ')) == ticks;
}

std::string error(std::string_view code, std::string_view message) {
    return "{\"type\":\"error\",\"code\":" + jsonString(code) +
           ",\"message\":" + jsonString(message) +
           ",\"probeNote\":" + jsonString(probeNote()) + "}";
}
} // namespace

int openPointSymbols(int exeFd) {
    int fd=-1;
    const auto result=resolve(exeFd,&fd);
    if (fd<0) throw std::runtime_error("无法打开匹配的调试信息。"+result.note);
    return fd;
}

SymbolCatalog discoverSymbols(int exeFd) {
    auto r = resolve(exeFd);
    if (r.code != "ok") throw std::runtime_error(r.note);
    return {std::move(r.catalog), r.metadata()};
}

std::string inspectTarget(int pid, std::string_view ticks, std::string_view boot) {
    const auto stale = [] { return error("identity","目标进程已退出、重启或更换映像，请重新选择。"); };
    const auto denied = [] { return error("permission","无法访问目标进程，请检查属主与调试权限。"); };
    std::string host;
    std::ifstream("/proc/sys/kernel/random/boot_id") >> host;
    if (pid <= 0 || boot.size() != 36 || boot != host) return stale();
    const auto path = "/proc/" + std::to_string(pid);
    File proc{open(path.c_str(),O_DIRECTORY | O_RDONLY | O_CLOEXEC)};
    if (proc.fd < 0) return errno == EACCES || errno == EPERM ? denied() : stale();
    struct stat owner{};
    if (fstat(proc.fd,&owner) || owner.st_uid != geteuid()) return denied();
    if (!matches(proc.fd,ticks)) return stale();
    File exe{openat(proc.fd,"exe",O_RDONLY | O_CLOEXEC)};
    if (exe.fd < 0) return errno == EACCES || errno == EPERM ? denied() : stale();
    struct stat st{};
    if (fstat(exe.fd,&st)) return stale();

    // Only test the direct authorization. A --watch-run parent may still
    // grant a Watch session through the independent, opt-in relay.
    File mem{openat(proc.fd,"mem",O_RDONLY | O_CLOEXEC)};
    const bool readable = mem.fd >= 0;
    try {
        auto r = resolve(exe.fd);
        File again{openat(proc.fd,"exe",O_RDONLY | O_CLOEXEC)};
        if (!matches(proc.fd,ticks) || !unchanged(st,again.fd)) return stale();
        const auto message = readable ? r.note :
            "无法直接读取进程内存，请检查调试权限。经授权的 --watch-run 会话可单独尝试。";
        return "{\"type\":\"info\",\"code\":" + jsonString(readable ? r.code : "permission") +
            ",\"message\":" + jsonString(message) +
            ",\"pid\":" + std::to_string(pid) + ",\"ticks\":" + jsonString(ticks) +
            ",\"readable\":" + (readable ? "true" : "false") +
            ",\"variablesCount\":" + std::to_string(r.catalog.variables.size()) + r.metadata() + "}";
    } catch (const std::runtime_error &e) {
        return error("invalid",e.what());
    }
}

} // namespace embwave::watch
