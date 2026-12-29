#include "sampler.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string_view>
#include <type_traits>

namespace embwave {
namespace {

// Linux comm, executable and mount names need not be UTF-8. Replace invalid octets
// before producing either a protobuf string or a JSON string.
void appendText(std::string& out, std::string_view s, bool json) {
    static constexpr char hex[] = "0123456789abcdef";
    if (json) out += '"';
    for (size_t i = 0; i < s.size();) {
        const auto c = static_cast<unsigned char>(s[i]);
        if (c < 128) {
            if (json && c < 32) {
                out += "\\u00";
                out += hex[c >> 4];
                out += hex[c & 15];
            } else {
                if (json && (c == '"' || c == '\\')) out += '\\';
                out += s[i];
            }
            ++i;
            continue;
        }
        const size_t n = c < 0xc2 || c > 0xf4 ? 0 : c < 0xe0 ? 2 : c < 0xf0 ? 3 : 4;
        bool valid = n && n <= s.size() - i;
        for (size_t j = 1; valid && j < n; ++j)
            valid = (s[i+j] & 0xc0) == 0x80;
        if (valid) {
            const auto b = static_cast<unsigned char>(s[i+1]);
            valid = !(c == 0xe0 && b < 0xa0) && !(c == 0xed && b >= 0xa0)
                 && !(c == 0xf0 && b < 0x90) && !(c == 0xf4 && b >= 0x90);
        }
        if (valid) out.append(s.data() + i, n);
        else out += "\xef\xbf\xbd";
        i += valid ? n : 1;
    }
    if (json) out += '"';
}

// Output-only subset used by protocol/snapshot.proto: unsigned varints,
// little-endian doubles, UTF-8 and nested messages. No target-side runtime.
class Message {
    std::string data_;
    bool json_;
    void limit() const {
        if (data_.size() > max_frame_bytes) throw std::length_error("snapshot exceeds 16 MiB");
    }
    void key(const char* name) {
        if (!json_) return;
        if (data_.size() > 1) data_ += ',';
        data_ += '"';
        data_ += name;
        data_ += "\":";
    }
    void varint(uint64_t n) {
        while (n >= 128) {
            data_ += static_cast<char>((n & 127) | 128);
            n >>= 7;
        }
        data_ += static_cast<char>(n);
    }
    void bytes(unsigned tag, const std::string& value) {
        if (!json_) {
            varint(tag * 8 + 2);
            varint(value.size());
        }
        data_ += value;
        limit();
    }
    template<class N, std::enable_if_t<std::is_integral_v<N>, int> = 0>
    void scalar(unsigned tag, N n) {
        if (!json_) {
            varint(tag * 8);
            varint(static_cast<uint64_t>(n));
        } else if constexpr (std::is_same_v<N, bool>) {
            data_ += n ? "true" : "false";
        } else data_ += std::to_string(n);
    }
    void scalar(unsigned tag, double value) {
        if (!std::isfinite(value)) throw std::runtime_error("non-finite sample");
        if (json_) {
            char number[48];
            std::snprintf(number, sizeof number, "%.17g", value);
            data_ += number;
        } else {
            uint64_t bits;
            static_assert(sizeof bits == sizeof value);
            std::memcpy(&bits, &value, sizeof bits);
            varint(tag * 8 + 1);
            for (int i = 0; i < 8; ++i) data_ += static_cast<char>(bits >> (8*i));
        }
    }
    void scalar(unsigned tag, const std::string& text) {
        if (json_) appendText(data_, text, true);
        else if (std::all_of(text.begin(), text.end(), [](unsigned char c) { return c < 128; }))
            bytes(tag, text);
        else {
            std::string clean;
            appendText(clean, text, false);
            bytes(tag, clean);
        }
    }
    template<class Fn>
    void nested(unsigned tag, Message& inner, Fn write) {
        inner.data_.clear();
        if (json_) inner.data_ += '{';
        write(inner);
        if (json_) inner.data_ += '}';
        bytes(tag, inner.data_);
    }
    template<class Range, class Fn>
    void list(const char* name, const Range& values, Fn write) {
        key(name);
        if (json_) data_ += '[';
        bool first = true;
        for (const auto& value : values) {
            if (json_ && !first) data_ += ',';
            first = false;
            write(value);
        }
        if (json_) data_ += ']';
    }
public:
    explicit Message(bool json, size_t reserve = 0) : json_(json) {
        if (reserve) data_.reserve(reserve);
        if (json_) data_ += '{';
    }
    template<class T>
    void field(unsigned tag, const char* name, const T& value) {
        key(name);
        scalar(tag, value);
    }
    template<class T>
    void field(unsigned tag, const char* name, const std::optional<T>& value) {
        if (value) field(tag, name, *value);
        else missing(name);
    }
    void text(unsigned tag, const char* name, const std::string& s) {
        if (s.empty()) missing(name);
        else field(tag, name, s);
    }
    void missing(const char* name) {
        if (json_) { key(name); data_ += "null"; }
    }
    template<class Range>
    void array(unsigned tag, const char* name, const Range& values) {
        list(name, values, [&](const auto& v) { scalar(tag, v); });
    }
    template<class Fn>
    void object(unsigned tag, const char* name, Fn write) {
        key(name);
        Message inner(json_);
        nested(tag, inner, write);
    }
    template<class Range, class Fn>
    void rows(unsigned tag, const char* name, const Range& values, Fn write) {
        // Preserve the scratch buffer across all rows of this repeated field.
        Message row(json_);
        list(name, values, [&](const auto& v) {
            nested(tag, row, [&](Message& child) { write(child, v); });
        });
    }
    std::string finish() {
        if (json_) data_ += '}';
        limit();
        return std::move(data_);
    }
};

void counters(Message& out, const NetCounters& c) {
    out.field(1, "bytes", c.bytes);
    out.field(2, "packets", c.packets);
    out.field(3, "errors", c.errors);
    out.field(4, "dropped", c.dropped);
    out.field(5, "bytes_per_sec", c.bytes_per_sec);
}

} // namespace

std::string jsonString(std::string_view value) {
    std::string out;
    appendText(out, value, true);
    return out;
}

std::string encode(const Snapshot& s, Format format) {
    const bool json = format == Format::JsonLines;
    const auto rows = std::min(s.tasks.processes.size(), ProcessSampler::max_processes);
    Message out(json, 4096 + rows * (json ? 240 : 64));
    out.field(1, "schema_version", 1);
    out.field(2, "session_id", s.session_id);
    out.field(3, "seq", s.seq);
    out.field(4, "monotonic_ns", s.monotonic_ns);
    out.field(5, "elapsed_ns", s.elapsed_ns);
    out.field(6, "interval_ms", s.interval_ms);
    out.object(7, "host", [&](Message& w) {
        const auto& h = s.host;
        w.field(1, "arch", h.arch);
        w.field(2, "hostname", h.hostname);
        w.text(3, "boot_id", h.boot_id);
        w.field(4, "clock_ticks", h.clock_ticks);
        w.field(5, "page_size", h.page_size);
        w.field(6, "kernel", h.kernel);
        w.text(7, "os", h.os);
        w.text(8, "cpu_model", h.cpu_model);
        w.text(9, "board", h.board);
    });
    out.object(8, "collector", [&](Message& w) {
        w.field(1, "version", std::string(EMBWAVE_VERSION));
        w.field(2, "pid", s.pid);
        w.field(3, "rss_bytes", s.rss_bytes);
        w.field(4, "cpu_pct", s.cpu_pct);
        w.field(5, "sample_us", s.sample_us);
        w.field(6, "skipped_intervals", s.skipped_intervals);
        w.field(7, "dropped_snapshots", 0); // synchronous writer, no sender queue
        w.field(8, "supports_paths", s.supports_paths);
    });
    const auto& sys = s.system;
    out.field(9, "uptime_sec", sys.uptime_sec);
    if (sys.load) out.array(10, "load", *sys.load);
    else out.missing("load");
    out.field(11, "online_cpus", sys.online_cpus);
    out.rows(12, "cpus", sys.cpus, [](Message& w, const CpuSample& c) {
        w.field(1, "name", c.name);
        w.array(2, "ticks", c.ticks);
        w.field(3, "busy_pct", c.busy_pct);
        if (c.pct) w.array(4, "pct", *c.pct);
        else w.missing("pct");
    });
    out.object(13, "memory", [&](Message& w) {
        const auto& m = sys.memory;
        w.field(1, "total_bytes", m.total_bytes);
        w.field(2, "available_bytes", m.available_bytes);
        w.field(3, "used_bytes", m.used_bytes);
        w.field(4, "cached_bytes", m.cached_bytes);
        w.field(5, "swap_total_bytes", m.swap_total_bytes);
        w.field(6, "swap_free_bytes", m.swap_free_bytes);
        w.field(7, "swap_used_bytes", m.swap_used_bytes);
    });
    out.rows(14, "interfaces", sys.interfaces, [](Message& w, const NetSample& n) {
        w.field(1, "name", n.name);
        w.field(2, "ifindex", n.ifindex);
        w.text(3, "operstate", n.operstate);
        w.array(4, "addresses", n.addresses);
        w.object(5, "rx", [&](Message& x) { counters(x, n.rx); });
        w.object(6, "tx", [&](Message& x) { counters(x, n.tx); });
    });
    out.rows(15, "processes", s.tasks.processes, [](Message& w, const Process& p) {
        w.field(1, "pid", p.pid);
        w.field(2, "ppid", p.ppid);
        w.field(3, "name", p.name);
        w.field(4, "state", p.state);
        w.field(5, "start_ticks", p.start_ticks);
        w.field(6, "cpu_ticks", p.cpu_ticks);
        w.field(7, "threads", p.threads);
        w.field(8, "rss_bytes", p.rss_bytes);
        w.field(9, "virt_bytes", p.virt_bytes);
        w.field(10, "uid", p.uid);
        w.field(11, "cpu_pct", p.cpu_pct);
        w.field(12, "exe_path", p.exe_path);
    });
    out.rows(16, "filesystems", s.storage.filesystems, [](Message& w, const Filesystem& f) {
        w.field(1, "mountpoint", f.mountpoint);
        w.field(2, "type", f.type);
        if (f.error.empty()) {
            w.field(3, "total_bytes", f.total_bytes);
            w.field(4, "used_bytes", f.used_bytes);
            w.field(5, "available_bytes", f.available_bytes);
        } else {
            w.missing("total_bytes");
            w.missing("used_bytes");
            w.missing("available_bytes");
        }
        w.field(6, "used_pct", f.used_pct);
        w.text(7, "error", f.error);
    });
    out.field(17, "cpu_complete", sys.cpu_complete);
    out.field(18, "network_complete", sys.network_complete);
    out.field(19, "processes_complete", s.tasks.complete);
    out.field(20, "filesystems_complete", s.storage.complete);
    out.field(21, "skipped_processes", s.tasks.skipped);
    out.field(22, "process_count", s.tasks.processes.size());
    out.field(23, "thread_count", s.thread_count);
    out.field(24, "filesystems_sample_ns", s.filesystems_sample_ns);
    out.object(25, "process_diagnostics", [&](Message& w) {
        const auto& d = s.tasks.diagnostics;
        w.field(1, "vanished", d.vanished);
        w.field(2, "denied", d.denied);
        w.field(3, "read_error", d.read_error);
        w.field(4, "malformed", d.malformed);
        w.field(5, "capped", d.capped);
        w.field(6, "duplicate", d.duplicate);
        w.field(7, "uid_missing", d.uid_missing);
        w.field(8, "path_missing", d.path_missing);
        w.field(9, "scan_failed", d.scan_failed);
        w.field(10, "disabled", d.disabled);
        w.field(11, "self_missing", d.self_missing);
    });
    // Keep the field absent for the default off mode so older consumers see
    // byte-for-byte compatible snapshots. Capability diagnostics are present
    // when a scheduler backend was explicitly requested.
    if (s.scheduler.backend != "off") out.object(27, "scheduler", [&](Message& w) {
        const auto& scheduler = s.scheduler;
        w.text(1, "backend", scheduler.backend);
        w.field(2, "supported", scheduler.supported);
        w.field(3, "permission_denied", scheduler.permission_denied);
        w.field(4, "lost_events", scheduler.lost_events);
        w.field(5, "parse_errors", scheduler.parse_errors);
        w.field(6, "events_seen", scheduler.events_seen);
        w.rows(7, "events", scheduler.events, [](Message& e, const SchedulerEvent& event) {
            e.field(1, "start_ns", event.start_ns);
            e.field(2, "end_ns", event.end_ns);
            e.field(3, "pid", event.pid);
            e.field(4, "tid", event.tid);
            e.field(5, "cpu", event.cpu);
            e.text(6, "comm", event.comm);
            e.text(7, "state", event.state);
            e.text(8, "source", event.source);
        });
        w.text(8, "status", scheduler.status);
    });
    // Keep the optional RAW clock as the final field so the byte-level
    // compatibility fixture can compare the old payload prefix.
    out.field(26, "monotonic_raw_ns", s.monotonic_raw_ns);

    auto payload = out.finish();
    if (format == Format::JsonLines) {
        payload += '\n';
    } else {
        const uint32_t n = static_cast<uint32_t>(payload.size());
        const char prefix[]{char(n >> 24), char(n >> 16), char(n >> 8), char(n)};
        payload.insert(0, prefix, sizeof prefix);
    }
    return payload;
}

} // namespace embwave
