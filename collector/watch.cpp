#include "watch.h"
#include "sampler.h"

#include <elf.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <cstdio>
#include <cstring>
#include <limits>

namespace embwave::watch {
namespace {

[[noreturn]] void stale() {
    throw Error("identity", "目标进程已退出、重启或更换映像。请在进程列表重新选择。");
}
[[noreturn]] void denied() {
    throw Error("permission", "读取被拒绝。请检查进程属主、调试权限和 Yama。若允许重启，可在设备终端用 embwave-collector --watch-run 启动自己的程序，详见 F1。");
}

uint64_t number(std::string_view s) {
    uint64_t value = 0;
    const auto end = s.data() + s.size();
    const auto r = std::from_chars(s.data(), end, value);
    if (r.ec != std::errc{} || r.ptr != end) throw Error("command", "无效的数字参数");
    return value;
}

std::string frame(const std::string &json) {
    if (json.size() > max_frame_bytes) throw Error("symbols", "变量目录过大");
    std::string payload;
    for (int n : {24,16,8,0}) payload += static_cast<char>((json.size() >> n) & 0xff);
    return payload + json;
}

void readExact(int fd, void *out, size_t n, uint64_t pos) {
    if (pos > uint64_t(INT64_MAX) - n ||
            pread(fd, out, n, static_cast<off_t>(pos)) != static_cast<ssize_t>(n))
        throw Error("symbols", "ELF 程序头不完整");
}

// AT_PHDR is the live address of the main program's header table. Locate
// that table in a LOAD segment to support PIE, non-PIE and 4K/64K pages.
uint64_t loadBias(int fd, int aux) {
    Elf64_Ehdr e{};
    readExact(fd, &e, sizeof e, 0);
    if (memcmp(e.e_ident, ELFMAG, SELFMAG) || e.e_ident[EI_CLASS] != ELFCLASS64 ||
        e.e_ident[EI_DATA] != ELFDATA2LSB || (e.e_type != ET_DYN && e.e_type != ET_EXEC) ||
        (e.e_machine != EM_AARCH64 && e.e_machine != EM_X86_64) ||
        !e.e_phnum || e.e_phnum > 1024 || e.e_phentsize != sizeof(Elf64_Phdr))
        throw Error("symbols", "仅支持 x86_64 或 ARM64 小端 Linux ELF 主程序");
    uint64_t live = 0;
    Elf64_auxv_t item{};
    for (int i=0; i<256 && read(aux,&item,sizeof item)==sizeof item && item.a_type; ++i)
        if (item.a_type==AT_PHDR) live=item.a_un.a_val;
    std::vector<Elf64_Phdr> headers(e.e_phnum);
    const size_t bytes = headers.size() * sizeof(Elf64_Phdr);
    readExact(fd, headers.data(), bytes, e.e_phoff);
    for (const auto &ph : headers) {
        if (ph.p_type != PT_LOAD || ph.p_offset > e.e_phoff || ph.p_filesz < bytes) continue;
        const auto delta = e.e_phoff - ph.p_offset;
        if (delta > ph.p_filesz - bytes || !live || ph.p_vaddr > live || delta > live - ph.p_vaddr) continue;
        const auto bias = live - ph.p_vaddr - delta;
        if (e.e_type == ET_EXEC && bias) break;
        return bias;
    }
    throw Error("symbols", "无法从主程序加载段和 AT_PHDR 确认映射位置");
}

std::string value(const Variable &v, uint64_t raw) {
    if (v.kind == Kind::Bool) return raw ? "1" : "0";
    if (v.kind == Kind::Unsigned) return std::to_string(raw);
    if (v.kind == Kind::Signed) {
        const uint64_t sign = uint64_t(1) << (v.size * 8 - 1);
        if (raw & sign) return "-" + std::to_string(sign - (raw ^ sign));
        return std::to_string(raw);
    }
    char buffer[64];
    if (v.size == 4) {
        float f;
        std::memcpy(&f, &raw, 4);
        std::snprintf(buffer, sizeof buffer, "%.9g", double(f));
    } else {
        double d;
        std::memcpy(&d, &raw, 8);
        std::snprintf(buffer, sizeof buffer, "%.17g", d);
    }
    return buffer;
}
} // namespace

std::string failure(const Error &err) {
    return frame("{\"type\":\"error\",\"code\":" + jsonString(err.code) +
                 ",\"message\":" + jsonString(err.what()) + "}");
}

Reader::File::~File() { if (fd >= 0) close(fd); }

void Reader::check() const {
    File stat{openat(proc_.fd, "stat", O_RDONLY | O_CLOEXEC)};
    std::array<char,4096> buf{};
    const auto n = read(stat.fd, buf.data(), buf.size());
    if (n <= 0) stale();
    std::string_view line(buf.data(),size_t(n));
    const auto end = line.rfind(')');
    if (end==line.npos || line.size()-end<4 || line[end+2]=='Z' || line[end+2]=='X') stale();
    line.remove_prefix(end+2);
    for (int i=3; i<22; ++i) {
        const auto pos=line.find(' ');
        if (pos==line.npos) stale();
        line.remove_prefix(pos+1);
    }
    if (number(line.substr(0,line.find(' '))) != start_) stale();
}

Reader::Reader(int pid, std::string_view ticks, std::string_view boot) : start_(number(ticks)) {
    File bootFile{open("/proc/sys/kernel/random/boot_id",O_RDONLY|O_CLOEXEC)};
    char text[64];
    if (pid<=0 || boot.size()!=36 || read(bootFile.fd,text,sizeof text)!=37 ||
        std::string_view(text,36)!=boot) stale();
    proc_.fd = open(("/proc/"+std::to_string(pid)).c_str(),O_DIRECTORY|O_RDONLY|O_CLOEXEC);
    if (proc_.fd < 0) {
        if (errno==EACCES || errno==EPERM) denied();
        stale();
    }
    struct stat st{};
    if (fstat(proc_.fd,&st) || st.st_uid!=geteuid()) denied();
    check();
    // This read-only fd is tied to this particular mm. Even an exec of
    // the same binary invalidates it. Never reopen a numeric PID on failure.
    mem_.fd = openat(proc_.fd,"mem",O_RDONLY|O_CLOEXEC);
    File exe{openat(proc_.fd,"exe",O_RDONLY|O_CLOEXEC)};
    File aux{openat(proc_.fd,"auxv",O_RDONLY|O_CLOEXEC)};
    if (mem_.fd<0 || exe.fd<0 || aux.fd<0) { check(); denied(); }
    bias_ = loadBias(exe.fd,aux.fd);
    try { catalog_=discover(exe.fd); }
    catch (const std::exception &e) { throw Error("symbols",e.what()); }
    if (catalog_.variables.empty() || catalog_.variables.size()>4096)
        throw Error("symbols","没有可读取的静态数值变量。请确认主程序保留了 DWARF 调试信息（-g）。");
    for (const auto &v : catalog_.variables) {
        if ((v.size!=1 && v.size!=2 && v.size!=4 && v.size!=8) ||
            (v.kind==Kind::Float && v.size<4) || bias_>uint64_t(INT64_MAX)-v.size ||
            v.address>uint64_t(INT64_MAX)-bias_-v.size)
            throw Error("symbols","无效的静态变量范围");
    }
    check();
}

std::string Reader::catalogFrame() const {
    std::string json="{\"type\":\"catalog\",\"note\":"+jsonString(catalog_.note)+",\"variables\":[";
    for (const auto &v : catalog_.variables) {
        if (json.back()!='[') json+=',';
        json+="{\"name\":"+jsonString(v.name)+",\"type\":"+jsonString(v.type)+
              ",\"integer\":"+(v.kind==Kind::Float ? "false" : "true")+"}";
    }
    return frame(json+"]}");
}

void Reader::select(std::string_view args) {
    const auto next = [&] {
        const auto end = args.find(' ');
        const auto part = args.substr(0,end);
        args.remove_prefix(end==args.npos ? args.size() : end+1);
        return number(part);
    };
    const auto rev=next(), ms=next();
    if (rev<=rev_ || rev>UINT32_MAX || ms<10 || ms>1000)
        throw Error("command","无效的订阅序号或周期");
    std::vector<size_t> ids;
    while (!args.empty()) {
        const auto id=next();
        if (id>=catalog_.variables.size() || ids.size()>=8 || std::find(ids.begin(),ids.end(),id)!=ids.end())
            throw Error("command","目录序号无效、重复或超过 8 路");
        ids.push_back(id);
    }
    selected_=std::move(ids);
    rev_=uint32_t(rev);
    interval_=uint32_t(ms);
}

std::string Reader::sample() const {
    check();
    if (selected_.empty()) return frame("{\"type\":\"idle\"}");
    std::array<uint64_t,8> data{};
    const uint64_t us=monotonicNs()/1000;
    for (size_t i=0;i<selected_.size();++i) {
        const auto &v=catalog_.variables[selected_[i]];
        const auto n=pread(mem_.fd,&data[i],v.size,static_cast<off_t>(bias_+v.address));
        if (!n) stale();
        if (n!=static_cast<ssize_t>(v.size)) {
            check();
            throw Error("read","目标变量不可读，已停止本次观察。");
        }
    }
    std::string json="{\"type\":\"sample\",\"rev\":"+std::to_string(rev_)+",\"us\":"+
                     std::to_string(us)+",\"values\":[";
    for (size_t i=0;i<selected_.size();++i) {
        if (i) json+=',';
        json+=jsonString(value(catalog_.variables[selected_[i]],data[i]));
    }
    return frame(json+"]}");
}
} // namespace embwave::watch
