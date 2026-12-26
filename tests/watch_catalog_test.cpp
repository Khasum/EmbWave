#include "watch_catalog.h"

#include <cstdio>
#include <elf.h>
#include <fcntl.h>
#include <iostream>
#include <map>
#include <stdexcept>
#include <unistd.h>

#define CHECK(test) do { if (!(test)) { std::cerr << __LINE__ << " failed: " #test "\n"; return 1; } } while (false)

using namespace embwave::watch;

static bool rejected(int fd) {
    try {
        discover(fd);
        return false;
    } catch (const std::runtime_error &) { return true; }
}

int main(int argc, char **argv) {
    CHECK(argc == 2);
    const int fd = open(argv[1], O_RDONLY | O_CLOEXEC);
    CHECK(fd >= 0 && lseek(fd, 3, SEEK_SET) == 3);
    auto catalog = discover(fd);
    CHECK(lseek(fd, 0, SEEK_CUR) == 3);
    CHECK(!catalog.note.empty()); // Fixture contains an array of 130 elements.
    std::map<std::string, Variable> table;
    for (const auto &v : catalog.variables) {
        CHECK(table.emplace(v.name, v).second);
        CHECK(!v.type.empty() && v.size && v.address);
        CHECK(v.name.find(".ptr") == std::string::npos);
        CHECK(v.name.find(".flags") == std::string::npos);
        CHECK(v.name.find("local") == std::string::npos);
        CHECK(v.name.find("perThread") == std::string::npos);
    }
    CHECK(table.count("many[127]") && !table.count("many[128]"));
    CHECK(table.count("main::tick") && table.count("main::tick#2"));
    CHECK(table.at("main::tick").address != table.at("main::tick#2").address);
    CHECK(table.at("bias").kind == Kind::Float && table.at("bias").size == 4);
    CHECK(table.at("app::Frame::stamp").kind == Kind::Signed);
    CHECK(table.at("app::frames[1].time").size == 8);
    CHECK(table.at("app::frames[1].time").kind == Kind::Float);
    CHECK(table.at("app::frames[0].gate").kind == Kind::Bool);
    CHECK(table.at("app::frames[0].phase").kind == Kind::Unsigned);
    CHECK(table.at("app::frames[0].phase").size == 1);
    const auto &channel = table.at("app::frames[1].channels[1][2]");
    CHECK(channel.kind == Kind::Signed && channel.size == 2);
    CHECK(channel.address == table.at("app::frames[1].time").address + 8 + 5*2);

    // Corrupt a private anonymous copy of the ELF, never the original target.
    auto file = std::tmpfile();
    CHECK(file);
    const auto scratch = fileno(file);
    CHECK(rejected(scratch));
    Elf64_Ehdr header{};
    CHECK(pread(fd, &header, sizeof header, 0) == sizeof header);
    CHECK(write(scratch, &header, sizeof header) == sizeof header);
    CHECK(rejected(scratch));
    CHECK(lseek(fd, sizeof header, SEEK_SET) == sizeof header);
    char buf[4096];
    for (;;) {
        const auto len = read(fd, buf, sizeof buf);
        CHECK(len >= 0);
        if (!len) break;
        CHECK(write(scratch, buf, len) == len);
    }
    close(fd);
    CHECK(discover(scratch).variables.size() == table.size());
    auto damaged = header;
    damaged.e_shoff = UINT64_MAX-1;
    CHECK(pwrite(scratch, &damaged, sizeof damaged, 0) == sizeof damaged);
    CHECK(rejected(scratch));
    damaged = header;
    damaged.e_shnum = 0;
    CHECK(pwrite(scratch, &damaged, sizeof damaged, 0) == sizeof damaged);
    CHECK(rejected(scratch));
    CHECK(pwrite(scratch, &header, sizeof header, 0) == sizeof header);
    // Only the original debug sections are trusted for these bounds checks.
    // Corrupt each in turn and prove that neither crosses its section limit.
    std::vector<Elf64_Shdr> sections(header.e_shnum);
    const auto bytes = sections.size() * sizeof(Elf64_Shdr);
    CHECK(pread(scratch, sections.data(), bytes, header.e_shoff) == ssize_t(bytes));
    const auto &names = sections.at(header.e_shstrndx);
    std::string labels(names.sh_size, '\0');
    CHECK(pread(scratch, labels.data(), labels.size(), names.sh_offset) == ssize_t(labels.size()));
    int damagedCount = 0;
    for (const auto &section : sections) {
        const std::string name(labels.c_str() + section.sh_name);
        if (name != ".debug_info" && name != ".debug_abbrev") continue;
        auto shortened = section;
        shortened.sh_size = 1;
        const off_t at = header.e_shoff + (&section - sections.data()) * sizeof(Elf64_Shdr);
        CHECK(pwrite(scratch, &shortened, sizeof shortened, at) == sizeof shortened);
        CHECK(rejected(scratch));
        CHECK(pwrite(scratch, &section, sizeof section, at) == sizeof section);
        ++damagedCount;
    }
    CHECK(damagedCount == 2);
    // No storage is eligible if all load segments are executable.
    for (int i = 0; i < header.e_phnum; ++i) {
        const off_t at = header.e_phoff + i * sizeof(Elf64_Phdr);
        Elf64_Phdr segment{};
        CHECK(pread(scratch, &segment, sizeof segment, at) == sizeof segment);
        segment.p_flags |= PF_X;
        CHECK(pwrite(scratch, &segment, sizeof segment, at) == sizeof segment);
    }
    CHECK(rejected(scratch));
    std::fclose(file);
}
