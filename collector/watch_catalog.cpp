#include "watch_catalog.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <elf.h>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>
#include <string_view>
#include <sys/stat.h>
#include <unistd.h>

namespace embwave::watch {
namespace {

// A bounded subset of DWARF 4/5. Only literal address locations and constant
// member offsets are accepted. Never run a DWARF expression interpreter.
using Bytes = std::string_view;
using Clock = std::chrono::steady_clock;
constexpr uint64_t none = std::numeric_limits<uint64_t>::max();
constexpr size_t maxVariables = 4096, maxElements = 128;
[[noreturn]] void invalid() { throw std::runtime_error("ELF 或 DWARF 数据不完整，无法安全解析变量"); }
[[noreturn]] void limited() { throw std::runtime_error("调试信息超出解析限制，请使用精简的调试信息"); }

struct Budget {
    const Clock::time_point deadline = Clock::now() + std::chrono::seconds(3);
    unsigned operations = 0;
    void step() {
        if (++operations > 16000000 || (!(operations & 4095) && Clock::now() > deadline)) limited();
    }
};

struct Cursor {
    Bytes bytes;
    size_t pos = 0;
    bool done() const { return pos == bytes.size(); }
    Bytes take(uint64_t n) {
        if (pos > bytes.size() || n > bytes.size() - pos) invalid();
        auto result = bytes.substr(pos, n);
        pos += n;
        return result;
    }
    uint64_t get(unsigned n) {
        uint64_t v = 0;
        if (n > sizeof v) invalid();
        auto chunk = take(n);
        std::memcpy(&v, chunk.data(), n); // Linux x86_64 and little-endian ARM64
        return v;
    }
    uint64_t leb(bool sign = false) {
        uint64_t v = 0;
        for (unsigned shift = 0; shift < 64; shift += 7) {
            uint64_t b = get(1);
            if (shift == 63 && b > 1 && !(sign && b == 127)) invalid();
            v |= (b & 127) << shift;
            if (!(b & 128)) {
                if (sign && (b & 64) && shift < 57) v |= none << (shift + 7);
                return v;
            }
        }
        invalid();
    }
    Bytes string() {
        const auto end = bytes.find('\0', pos);
        if (end == Bytes::npos) invalid();
        auto text = bytes.substr(pos, end-pos);
        pos = end+1;
        return text;
    }
};

Bytes nameAt(Bytes section, uint64_t offset) {
    if (offset >= section.size()) invalid();
    auto prefix = section.substr(offset, 257);
    auto end = prefix.find('\0');
    if (end == Bytes::npos) {
        if (prefix.size() < 257) invalid();
        return {};
    }
    return prefix.substr(0, end);
}

struct Elf {
    int fd;
    uint64_t total = 0;
    size_t remaining = 64 * 1024 * 1024;
    Elf64_Ehdr h{};
    std::vector<Elf64_Phdr> programs;
    std::vector<Elf64_Shdr> sections;
    std::string names;

    void read(uint64_t offset, uint64_t n, void *to) const {
        if (offset > total || n > total-offset) invalid();
        while (n) {
            const auto amount = pread(fd, to, n, offset);
            if (amount < 0 && errno == EINTR) continue;
            if (amount <= 0) invalid();
            offset += amount;
            n -= amount;
            to = static_cast<char *>(to) + amount;
        }
    }
    void load(const Elf64_Shdr &s, std::string &out) {
        if (s.sh_flags & SHF_COMPRESSED)
            throw std::runtime_error("请使用未压缩的 DWARF 调试信息（-gz=none）");
        if (!out.empty() || s.sh_type == SHT_NOBITS) invalid();
        if (s.sh_size > remaining) limited();
        remaining -= s.sh_size;
        out.resize(s.sh_size);
        read(s.sh_offset, s.sh_size, out.data());
    }

    explicit Elf(int file) : fd(file) {
        struct stat st{};
        if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size < 0) invalid();
        total = static_cast<uint64_t>(st.st_size);
        read(0, sizeof h, &h);
        if (std::memcmp(h.e_ident, ELFMAG, SELFMAG) || h.e_ident[EI_CLASS] != ELFCLASS64 ||
            h.e_ident[EI_DATA] != ELFDATA2LSB || (h.e_machine != EM_X86_64 && h.e_machine != EM_AARCH64) ||
            (h.e_type != ET_EXEC && h.e_type != ET_DYN))
            throw std::runtime_error("变量观测需要 Linux x86_64 或 ARM64 小端 ELF 主程序");
        if (h.e_phentsize != sizeof(Elf64_Phdr) || !h.e_phnum || h.e_phnum > 1024) invalid();
        programs.resize(h.e_phnum);
        read(h.e_phoff, programs.size() * sizeof(Elf64_Phdr), programs.data());
        if (!h.e_shnum) return;
        if (h.e_shentsize != sizeof(Elf64_Shdr) || h.e_shstrndx >= h.e_shnum) invalid();
        sections.resize(h.e_shnum);
        read(h.e_shoff, sections.size() * sizeof(Elf64_Shdr), sections.data());
        load(sections[h.e_shstrndx], names);
    }
};

struct Image {
    std::string info, abbrev, strings, offsets, addresses;
    std::vector<Elf64_Phdr> loads;
    Image(int exeFd, int symbolsFd) {
        Elf symbols(symbolsFd);
        auto programs = symbolsFd == exeFd ? std::move(symbols.programs) : Elf(exeFd).programs;
        for (const auto &p : programs)
            if (p.p_type == PT_LOAD && (p.p_flags & PF_R) && !(p.p_flags & PF_X) &&
                p.p_memsz <= none - p.p_vaddr) loads.push_back(p);
        for (const auto &s : symbols.sections) {
            auto name = nameAt(symbols.names, s.sh_name);
            if (name == ".debug_info") symbols.load(s, info);
            if (name == ".debug_abbrev") symbols.load(s, abbrev);
            if (name == ".debug_str") symbols.load(s, strings);
            if (name == ".debug_str_offsets") symbols.load(s, offsets);
            if (name == ".debug_addr") symbols.load(s, addresses);
            if (name == ".zdebug_info")
                throw std::runtime_error("请使用未压缩的 DWARF 调试信息（-gz=none）");
        }
        if (info.empty() || abbrev.empty()) throw std::runtime_error("文件缺少完整的 DWARF 调试信息");
    }

    uint64_t available(uint64_t address) const {
        if (!address || address == none) return 0; // Discarded/tombstone locations.
        for (const auto &p : loads)
            if (address >= p.p_vaddr && address - p.p_vaddr < p.p_memsz)
                return p.p_memsz - (address - p.p_vaddr);
        return 0;
    }
};

// Standard encoding numbers from DWARF 5, section 7.
enum Tag : uint64_t {
    Array=1, Class=2, Enumeration=4, Member=0x0d, Structure=0x13, Typedef=0x16,
    Subrange=0x21, Base=0x24, Const=0x26, Subprogram=0x2e, VariableTag=0x34,
    Volatile=0x35, Restrict=0x37, Namespace=0x39
};
struct Attr { uint64_t key, form, implicit = 0; };
struct Abbrev {
    uint64_t tag;
    bool children;
    std::vector<Attr> fields;
};

using Abbreviations = std::map<uint64_t, Abbrev>;
Abbreviations abbreviations(Cursor p, Budget &budget) {
    Abbreviations result;
    size_t fields = 0;
    while (auto code = p.leb()) {
        if (result.size() >= 65536 || result.count(code)) invalid();
        auto &a = result[code];
        a.tag = p.leb();
        a.children = p.get(1) != 0;
        for (;;) {
            budget.step();
            Attr field{p.leb(), p.leb()};
            if (!field.key && !field.form) break;
            if (!field.key || !field.form) invalid();
            if (field.form == 0x21) field.implicit = p.leb(true);
            if (++fields > 262144) limited();
            a.fields.push_back(field);
        }
    }
    return result;
}

struct Value {
    uint64_t num = 0;
    Bytes data{};
    bool constant = false;
};
Value decode(Cursor &c, const Attr &a, unsigned width, uint64_t &form) {
    form = a.form;
    if (form == 0x16) form = c.leb(); // DW_FORM_indirect, no recursive forms
    switch (form) {
    case 0x01: case 0x14: case 0x20: case 0x24: return {c.get(8)};
    case 0x03: return {0, c.take(c.get(2))};
    case 0x04: return {0, c.take(c.get(4))};
    case 0x05: return {c.get(2), {}, true};
    case 0x06: return {c.get(4), {}, true};
    case 0x07: return {c.get(8), {}, true};
    case 0x08: return {0, c.string()};
    case 0x09: case 0x18: return {0, c.take(c.leb())};
    case 0x0a: return {0, c.take(c.get(1))};
    case 0x0b: return {c.get(1), {}, true};
    case 0x0c: case 0x11: case 0x25: case 0x29: return {c.get(1)};
    case 0x0d: return {c.leb(true), {}, true};
    case 0x0e: case 0x10: case 0x17: case 0x1d: case 0x1f: return {c.get(width)};
    case 0x0f: return {c.leb(), {}, true};
    case 0x12: case 0x26: case 0x2a: return {c.get(2)};
    case 0x13: case 0x1c: case 0x28: case 0x2c: return {c.get(4)};
    case 0x15: case 0x1a: case 0x1b: case 0x22: case 0x23: return {c.leb()};
    case 0x19: return {1};
    case 0x1e: c.take(16); return {};
    case 0x21: return {a.implicit, {}, true};
    case 0x27: case 0x2b: return {c.get(3)};
    default: throw std::runtime_error("调试信息包含暂不支持的 DWARF 属性格式");
    }
}

struct Entry {
    uint64_t offset = 0, tag = 0, type = 0, spec = 0, address = 0;
    uint64_t size = 0, encoding = 0, member = none, count = 0;
    Bytes name{};
    size_t parent = 0, end = 0;
    bool skip = false;
};

uint64_t indexed(Bytes table, uint64_t base, uint64_t index, unsigned width) {
    if (base > table.size() || index >= (table.size() - base) / width) invalid();
    return Cursor{table, base + index * width}.get(width);
}

// References use section offsets, never host pointers. A fresh table for each
// compilation unit bounds memory and skips unresolved cross-unit references.
struct Unit {
    const Image &image;
    Budget &budget;
    std::vector<Entry> entries{{}};
    uint64_t strBase = none, addrBase = none;

    void parse(Cursor c, uint64_t start, unsigned width, const Abbreviations &abbreviations) {
        std::vector<size_t> parents{0};
        while (!c.done()) {
            budget.step();
            const auto offset = c.pos;
            auto code = c.leb();
            if (!code) {
                if (parents.size() < 2) invalid();
                entries[parents.back()].end = entries.size();
                parents.pop_back();
                continue;
            }
            auto it = abbreviations.find(code);
            if (it == abbreviations.end()) invalid();
            const auto &a = it->second;
            if (entries.size() >= 262144 || parents.size() > 128) limited();
            Entry r;
            r.tag = a.tag;
            r.offset = offset;
            r.parent = parents.back();
            r.end = entries.size() + 1;
            for (const auto &field : a.fields) {
                budget.step();
                uint64_t form = 0;
                const auto v = decode(c, field, width, form);
                uint64_t ref = 0;
                if (form == 0x10) ref = v.num;
                if (form >= 0x11 && form <= 0x15 && v.num < c.bytes.size()-start)
                    ref = start + v.num;
                switch (field.key) {
                case 0x02: // DW_AT_location
                    if (r.tag == VariableTag && form == 0x18 && !v.data.empty()) {
                        Cursor expr{v.data};
                        auto op = expr.get(1);
                        if (op == 3 && v.data.size() == 9) r.address = expr.get(8); // DW_OP_addr
                        if (op == 0xa1 && addrBase != none) { // DW_OP_addrx
                            auto idx = expr.leb();
                            if (expr.done()) r.address = indexed(image.addresses, addrBase, idx, 8);
                        }
                    }
                    break;
                case 0x03: // DW_AT_name
                    if (!r.parent) break;
                    if (form == 8) r.name = v.data;
                    if (form == 0x0e) r.name = nameAt(image.strings, v.num);
                    if ((form == 0x1a || (form >= 0x25 && form <= 0x28)) && strBase != none)
                        r.name = nameAt(image.strings, indexed(image.offsets, strBase, v.num, width));
                    if (r.name.size() > 256 || std::any_of(r.name.begin(), r.name.end(),
                            [](unsigned char ch){ return ch < 32 || ch == 127; })) r.name = {};
                    break;
                case 0x0b: if (v.constant) r.size = v.num; break; // byte_size
                case 0x0c: case 0x0d: case 0x2e: case 0x51: case 0x6b:
                    r.skip = true; break; // bit fields and non-default strides
                case 0x22: if (!v.constant || v.num != 0) r.skip = true; break; // lower_bound
                case 0x2f: if (v.constant) r.count = v.num + 1; break; // upper_bound
                case 0x31: case 0x47: r.spec = ref; break; // abstract_origin / specification
                case 0x37: if (v.constant) r.count = v.num; break;
                case 0x38: if (v.constant) r.member = v.num; break; // data_member_location
                case 0x3e: if (v.constant) r.encoding = v.num; break;
                case 0x49: r.type = ref; break;
                case 0x72: if (!r.parent && form == 0x17) strBase = v.num; break;
                case 0x73: if (!r.parent && form == 0x17) addrBase = v.num; break;
                }
            }
            if (a.children) parents.push_back(entries.size());
            entries.push_back(r);
        }
        if (parents.size() != 1) invalid();
    }

    const Entry *lookup(uint64_t offset) const {
        if (!offset) return nullptr;
        budget.step();
        auto it = std::lower_bound(entries.begin(), entries.end(), offset,
            [](const Entry &e, uint64_t off){ return e.offset < off; });
        return it == entries.end() || it->offset != offset ? nullptr : &*it;
    }
    const Entry *resolve(uint64_t offset) const {
        for (unsigned i = 0; i < 32; ++i) {
            auto t = lookup(offset);
            if (!t || t->skip) return nullptr;
            if (t->tag != Typedef && t->tag != Volatile && t->tag != Const && t->tag != Restrict) return t;
            offset = t->type;
        }
        return nullptr;
    }
};

struct Builder {
    Catalog result;
    std::set<std::pair<std::string, uint64_t>> seen;
    std::map<std::string, unsigned> duplicates;
    bool truncated = false;
    bool full() const { return result.variables.size() == maxVariables; }

    void expand(const Unit &u, const Entry &t, const std::string &name, uint64_t addr,
                uint64_t capacity, unsigned depth = 0) {
        u.budget.step();
        if (full() || depth >= 24 || name.size() > 256) { truncated = true; return; }
        const auto firstChild = static_cast<size_t>(&t - u.entries.data()) + 1;
        if (t.tag == Array) {
            const auto *item = u.resolve(t.type);
            if (!item || !item->size || item->size > capacity) return;
            std::vector<uint64_t> dimensions;
            uint64_t total = 1;
            for (size_t i = firstChild; i < t.end; i = u.entries[i].end) {
                u.budget.step();
                const auto &d = u.entries[i];
                if (d.tag != Subrange || d.skip || !d.count || dimensions.size() >= 8 ||
                    d.count > capacity / item->size / total) return;
                dimensions.push_back(d.count);
                total *= d.count;
            }
            if (dimensions.empty()) return;
            if (total > maxElements) truncated = true;
            for (size_t i = 0; i < total && i < maxElements; ++i) {
                std::string suffix;
                size_t index = i;
                for (auto n = dimensions.rbegin(); n != dimensions.rend(); ++n) {
                    suffix = "[" + std::to_string(index % *n) + "]" + suffix;
                    index /= *n;
                }
                expand(u, *item, name + suffix, addr + i * item->size, item->size, depth+1);
                if (full()) break;
            }
            return;
        }
        if (!t.size || t.size > capacity) return;
        if (t.tag == Structure || t.tag == Class) {
            for (size_t i = firstChild; i < t.end; i = u.entries[i].end) {
                u.budget.step();
                const auto &m = u.entries[i];
                if (m.tag != Member || m.skip || m.name.empty() || m.member >= t.size) continue;
                if (auto child = u.resolve(m.type))
                    expand(u, *child, name + "." + std::string(m.name), addr + m.member,
                           t.size - m.member, depth+1);
                if (full()) break;
            }
            return;
        }
        if (t.tag != Base && t.tag != Enumeration) return;
        if (t.size != 1 && t.size != 2 && t.size != 4 && t.size != 8) return;
        auto encoding = t.encoding;
        if (t.tag == Enumeration && !encoding) {
            const auto *base = u.resolve(t.type);
            if (!base || base->tag != Base || base->size != t.size) return;
            encoding = base->encoding;
        }
        Kind kind;
        switch (encoding) {
        case 2: if (t.size != 1) return; kind = Kind::Bool; break;
        case 4: if (t.size < 4) return; kind = Kind::Float; break;
        case 5: case 6: kind = Kind::Signed; break;
        case 7: case 8: kind = Kind::Unsigned; break;
        default: return;
        }
        if (!seen.emplace(name, addr).second) return;
        auto display = name;
        auto &index = duplicates[name];
        if (++index > 1) display += "#" + std::to_string(index);
        const auto type = t.name.empty() && t.tag == Enumeration ? "enum" : t.name;
        if (display.size() > 256 || type.empty() || type.size() > 128) return;
        result.variables.push_back({display, std::string(type), addr, kind, unsigned(t.size)});
    }

    void append(const Unit &u) {
        for (const auto &r : u.entries) {
            if (full()) { truncated = true; return; }
            if (r.tag != VariableTag || !r.address || r.skip) continue;
            auto capacity = u.image.available(r.address);
            if (!capacity) continue;
            const Entry *decl = &r;
            for (unsigned i=0; i<16 && decl->spec; ++i) {
                auto next = u.lookup(decl->spec);
                if (!next) break;
                decl = next;
            }
            const auto *type = u.resolve(r.type ? r.type : decl->type);
            if (!type || decl->name.empty()) continue;
            std::string name(decl->name);
            for (auto i = decl->parent; i && name.size() <= 256; i = u.entries[i].parent) {
                const auto &p = u.entries[i];
                if ((p.tag == Namespace || p.tag == Structure || p.tag == Class || p.tag == Subprogram)
                    && !p.name.empty()) name = std::string(p.name) + "::" + name;
            }
            expand(u, *type, name, r.address, capacity);
        }
    }
};
} // namespace

ElfIdentity identifyElf(int fd) {
    Elf elf(fd);
    ElfIdentity id;
    id.machine = elf.h.e_machine;
    id.type = elf.h.e_type;
    size_t noteBudget = 1024 * 1024;
    auto notes = [&](uint64_t pos, uint64_t size) {
        if (size > noteBudget) limited();
        noteBudget -= size;
        std::string bytes(size, '\0');
        elf.read(pos, size, bytes.data());
        Cursor c{bytes};
        while (bytes.size() - c.pos >= 12) {
            const auto n = c.get(4), len = c.get(4), type = c.get(4);
            const auto name = c.take((n+3) & ~uint64_t(3)).substr(0,n);
            const auto desc = c.take((len+3) & ~uint64_t(3)).substr(0,len);
            if (type != NT_GNU_BUILD_ID || name != Bytes("GNU\0",4)) continue;
            if (len < 2 || len > 64) invalid();
            constexpr char digits[] = "0123456789abcdef";
            std::string hex;
            for (unsigned char b : desc) {
                hex += digits[b >> 4];
                hex += digits[b & 15];
            }
            if (!id.buildId.empty() && id.buildId != hex) invalid();
            id.buildId = std::move(hex);
        }
    };
    for (const auto &s : elf.sections) {
        const auto name = nameAt(elf.names, s.sh_name);
        if (name == ".debug_info" || name == ".zdebug_info") id.embedded = true;
        if (name == ".note.gnu.build-id" && s.sh_type == SHT_NOTE)
            notes(s.sh_offset, s.sh_size);
        if (name != ".gnu_debuglink") continue;
        if (!id.debugLink.empty() || !s.sh_size || s.sh_size > 260) invalid();
        std::string link;
        elf.load(s, link);
        Cursor c{link};
        const auto file = c.string();
        if (file.empty() || file == "." || file == ".." || file.find('/') != Bytes::npos ||
            std::any_of(file.begin(),file.end(),[](unsigned char ch){return ch < 32 || ch == 127;}))
            throw std::runtime_error("ELF 的 .gnu_debuglink 必须是文件名");
        id.debugLink = std::string(file);
        c.pos = (c.pos + 3) & ~size_t(3);
        id.debugCrc = static_cast<uint32_t>(c.get(4));
        if (!c.done()) invalid();
    }
    // A stripped program can still carry GNU notes in a program header.
    if (id.buildId.empty())
        for (const auto &ph : elf.programs)
            if (ph.p_type == PT_NOTE && ph.p_align <= 4) notes(ph.p_offset, ph.p_filesz);
    return id;
}

Catalog discover(int exeFd) { return discover(exeFd,exeFd); }

Catalog discover(int exeFd, int symbolsFd) {
    Budget budget;
    const Image image(exeFd, symbolsFd);
    Cursor info{image.info};
    Builder builder;
    while (!info.done() && !builder.full()) {
        budget.step();
        const auto start = info.pos;
        uint64_t size = info.get(4);
        const unsigned width = size == 0xffffffff ? 8 : 4;
        if (width == 8) size = info.get(8);
        const size_t body = info.pos;
        info.take(size);
        Cursor c{info.bytes.substr(0, info.pos), body};
        const auto version = c.get(2);
        if (version != 4 && version != 5) continue;
        if (version == 5 && (c.get(1) != 1 || c.get(1) != 8)) continue;
        const auto abbrevOffset = c.get(width);
        if (version == 4 && c.get(1) != 8) continue;
        Unit unit{image, budget};
        unit.parse(c, start, width, abbreviations({image.abbrev, abbrevOffset}, budget));
        builder.append(unit);
    }
    if (builder.result.variables.empty())
        throw NoStaticVariables("未发现可读静态数值变量。需要 DWARF 4/5 和固定地址，栈变量、TLS、指针或被优化掉的变量不支持");
    if (builder.full() || builder.truncated)
        builder.result.note = "目录已限幅，最多 4096 个数值项，每个数组最多展开前 128 项";
    return std::move(builder.result);
}

} // namespace embwave::watch
