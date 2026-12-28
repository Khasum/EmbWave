#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace embwave::spool {

struct Identity {
    uint64_t pid=0;
    std::string startTicks;
    std::string bootId;
    std::string buildId;
    std::string sessionNonce;
};

struct Config {
    std::string directory;
    Identity identity;
    size_t maxBytes=16*1024*1024;
    size_t maxSegments=1024;
};

struct Record {
    uint64_t ordinal=0;
    uint64_t timestampNs=0;
    std::string payload;
};

struct Page {
    std::vector<Record> records;
    uint64_t nextOrdinal=0;
    bool hasMore=false;
    size_t bytes=0;
};

// Header-only result used to locate retained sessions after a collector
// restart. The caller must still construct a full Identity and call open()
// before reading payloads. Discovery never trusts a filename as an identity.
struct Discovery {
    Identity identity;
    std::string name;
    uint64_t bytes=0;
    uint64_t modifiedNs=0;
    bool hasRecords=false;
};

// A single-owner, append-only-on-disk spool for completed condition segments.
// The implementation is deliberately independent of Qt and the Point channel.
// Each rewrite is bounded by maxBytes and maxSegments, and each file is bound
// to the complete process/session identity in its header.
class SpoolStore final {
public:
    SpoolStore() = default;
    ~SpoolStore() = default;
    SpoolStore(const SpoolStore &) = delete;
    SpoolStore &operator=(const SpoolStore &) = delete;

    bool open(const Config &config,std::string *error=nullptr);
    bool append(uint64_t timestampNs,const std::string &payload,
                std::string *error=nullptr);
    // Return a bounded snapshot of all retained records in ordinal order.
    bool list(std::vector<Record> &records,std::string *error=nullptr) const;
    bool read(uint64_t afterOrdinal,size_t limit,size_t maxBytes,Page &page,
              std::string *error=nullptr) const;
    bool clear(std::string *error=nullptr);

    // Find valid spool headers for the same process instance. An empty
    // sessionNonce matches every session, while a non-empty value matches one
    // exact collector session. Payload CRCs are checked by open(), not here.
    static bool discover(const std::string &directory,const Identity &identity,
                         std::vector<Discovery> &results,
                         std::string *error=nullptr);

    bool ready() const { return ready_; }
    size_t size() const { return records_.size(); }
    size_t bytes() const { return recordBytes_; }
    const std::string &path() const { return path_; }

private:
    bool reload(std::string *error);
    bool rewrite(const std::vector<Record> &records,std::string *error);
    bool fail(std::string *error,const std::string &message) const;
    static std::string identityText(const Identity &identity);
    static std::string fileName(const Identity &identity);

    Config config_{};
    std::string identityText_;
    std::string path_;
    std::vector<Record> records_;
    size_t recordBytes_=0;
    bool ready_=false;
};

} // namespace embwave::spool
