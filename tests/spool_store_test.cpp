#include "spool_store.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

using embwave::spool::Config;
using embwave::spool::Discovery;
using embwave::spool::Identity;
using embwave::spool::Page;
using embwave::spool::SpoolStore;

#define CHECK(condition) do { \
    if (!(condition)) { \
        std::fprintf(stderr,"spool store assertion at %d: %s\n",__LINE__,#condition); \
        return 1; \
    } \
} while (false)

namespace {
std::string temporaryDirectory(const char *prefix) {
    std::string pattern=std::string("/tmp/")+prefix+"XXXXXX";
    std::vector<char> path(pattern.begin(),pattern.end());
    path.push_back('\0');
    const auto result=mkdtemp(path.data());
    return result ? std::string(result) : std::string();
}

Config configuration(const std::string &directory,const std::string &nonce="session-a") {
    Config config;
    config.directory=directory;
    config.identity=Identity{123,"456","boot-id","build-id",nonce};
    config.maxBytes=256;
    config.maxSegments=2;
    return config;
}

mode_t modeOf(const std::string &path) {
    struct stat info{};
    return stat(path.c_str(),&info)==0 ? info.st_mode & 0777 : 0;
}

bool overwriteLastByte(const std::string &path,unsigned char value) {
    std::fstream file(path,std::ios::in|std::ios::out|std::ios::binary);
    if (!file) return false;
    file.seekg(0,std::ios::end);
    const auto size=file.tellg();
    if (size<=0) return false;
    file.seekp(size-std::streamoff{1});
    file.put(static_cast<char>(value));
    file.flush();
    return static_cast<bool>(file);
}
}

int main() {
    const auto directory=temporaryDirectory("embwave-spool-");
    CHECK(!directory.empty());
    const auto cleanup=[&] { std::error_code ec; std::filesystem::remove_all(directory,ec); };

    auto config=configuration(directory);
    SpoolStore store;
    std::string error;
    CHECK(store.open(config,&error));
    CHECK(store.ready());
    CHECK(modeOf(directory)==0700);
    CHECK(modeOf(store.path())==0600);
    CHECK(store.size()==0 && store.bytes()==0);

    CHECK(store.append(100,"first",&error));
    CHECK(store.append(200,"second",&error));
    CHECK(store.append(300,"third",&error));
    CHECK(store.size()==2);
    CHECK(store.bytes()>0);
    std::vector<embwave::spool::Record> listed;
    CHECK(store.list(listed,&error));
    CHECK(listed.size()==2 && listed[0].ordinal==2 && listed[1].ordinal==3);
    CHECK(listed[0].payload=="second" && listed[1].payload=="third");
    struct stat fileInfo{};
    CHECK(stat(store.path().c_str(),&fileInfo)==0);
    CHECK(static_cast<size_t>(fileInfo.st_size)<=config.maxBytes);

    Page page;
    CHECK(store.read(0,1,128,page,&error));
    CHECK(page.records.size()==1 && page.records.front().ordinal==2);
    CHECK(page.records.front().timestampNs==200 && page.records.front().payload=="second");
    CHECK(page.hasMore && page.nextOrdinal==2 && page.bytes>0);
    CHECK(store.read(page.nextOrdinal,10,128,page,&error));
    CHECK(page.records.size()==1 && page.records.front().ordinal==3);
    CHECK(page.records.front().payload=="third" && !page.hasMore);
    CHECK(store.read(3,10,128,page,&error));
    CHECK(page.records.empty() && !page.hasMore);
    CHECK(!store.read(0,10,1,page,&error));

    SpoolStore reopened;
    CHECK(reopened.open(config,&error));
    CHECK(reopened.size()==2);
    CHECK(reopened.read(0,10,128,page,&error));
    CHECK(page.records.size()==2 && page.records[0].payload=="second" &&
          page.records[1].payload=="third");

    Config otherConfig=configuration(directory,"session-b");
    SpoolStore other;
    CHECK(other.open(otherConfig,&error));
    CHECK(other.path()!=store.path());
    CHECK(other.append(400,"other",&error));
    CHECK(other.size()==1 && reopened.size()==2);
    CHECK(modeOf(other.path())==0600);

    std::vector<Discovery> discovered;
    CHECK(SpoolStore::discover(directory,Identity{123,"456","boot-id","build-id",""},
                               discovered,&error));
    CHECK(discovered.size()==2);
    CHECK(discovered[0].identity.sessionNonce=="session-b" ||
          discovered[1].identity.sessionNonce=="session-b");
    CHECK(std::all_of(discovered.cbegin(),discovered.cend(),
                      [](const Discovery &item) { return item.hasRecords; }));
    for (const auto &item:discovered) {
        Config recoveredConfig=configuration(directory,item.identity.sessionNonce);
        SpoolStore recovered;
        CHECK(recovered.open(recoveredConfig,&error));
        CHECK(recovered.ready());
    }
    discovered.clear();
    CHECK(SpoolStore::discover(directory,Identity{123,"456","boot-id","build-id","session-a"},
                               discovered,&error));
    CHECK(discovered.size()==1 && discovered.front().identity.sessionNonce=="session-a");
    discovered.clear();
    CHECK(SpoolStore::discover(directory,Identity{123,"456","other-boot","build-id",""},
                               discovered,&error));
    CHECK(discovered.empty());

    CHECK(store.clear(&error));
    CHECK(store.size()==0 && store.bytes()==0);
    CHECK(store.read(0,10,128,page,&error));
    CHECK(page.records.empty() && !page.hasMore);
    SpoolStore cleared;
    CHECK(cleared.open(config,&error));
    CHECK(cleared.size()==0);
    CHECK(chmod(store.path().c_str(),0640)==0);
    SpoolStore wrongMode;
    CHECK(!wrongMode.open(config,&error));
    CHECK(chmod(store.path().c_str(),0600)==0);

    const auto crcDirectory=temporaryDirectory("embwave-spool-crc-");
    CHECK(!crcDirectory.empty());
    auto crcConfig=configuration(crcDirectory);
    SpoolStore crcStore;
    CHECK(crcStore.open(crcConfig,&error));
    CHECK(crcStore.append(500,"payload",&error));
    CHECK(overwriteLastByte(crcStore.path(),0));
    SpoolStore corrupt;
    CHECK(!corrupt.open(crcConfig,&error));
    std::error_code ec;
    std::filesystem::remove_all(crcDirectory,ec);

    const auto truncDirectory=temporaryDirectory("embwave-spool-trunc-");
    CHECK(!truncDirectory.empty());
    auto truncConfig=configuration(truncDirectory);
    SpoolStore truncStore;
    CHECK(truncStore.open(truncConfig,&error));
    CHECK(truncStore.append(600,"payload",&error));
    const auto truncSize=std::filesystem::file_size(truncStore.path());
    CHECK(truncSize>1);
    std::filesystem::resize_file(truncStore.path(),truncSize-1,ec);
    CHECK(!ec);
    SpoolStore truncated;
    CHECK(!truncated.open(truncConfig,&error));
    std::filesystem::remove_all(truncDirectory,ec);

    auto badConfig=configuration(directory);
    badConfig.maxBytes=1;
    SpoolStore invalid;
    CHECK(!invalid.open(badConfig,&error));
    badConfig=configuration(directory);
    badConfig.maxSegments=0;
    CHECK(!invalid.open(badConfig,&error));
    badConfig=configuration(directory);
    badConfig.identity.buildId.clear();
    CHECK(!invalid.open(badConfig,&error));
    CHECK(!store.append(700,"",&error));
    CHECK(!store.append(700,std::string(64*1024*1024+1,'x'),&error));

    cleanup();
    return 0;
}
