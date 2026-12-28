#include "spool_store.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fcntl.h>
#include <limits>
#include <memory>
#include <random>
#include <sstream>
#include <string_view>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include <dirent.h>

namespace embwave::spool {
namespace {
constexpr char magic[]="EWSP001";
constexpr size_t headerBytes=8+4+4;
constexpr size_t recordHeaderBytes=4+8+8+4;
constexpr uint32_t version=1;
constexpr uint32_t maxPayload=64*1024*1024;

void put32(std::string &out,uint32_t value) {
    for (unsigned i=0;i<4;++i) out.push_back(char((value>>(i*8))&0xff));
}
void put64(std::string &out,uint64_t value) {
    for (unsigned i=0;i<8;++i) out.push_back(char((value>>(i*8))&0xff));
}
bool get32(const std::string &data,size_t &at,uint32_t &value) {
    if (at+4>data.size()) return false;
    value=0;
    for (unsigned i=0;i<4;++i) value|=uint32_t(static_cast<unsigned char>(data[at++]))<<(i*8);
    return true;
}
bool get64(const std::string &data,size_t &at,uint64_t &value) {
    if (at+8>data.size()) return false;
    value=0;
    for (unsigned i=0;i<8;++i) value|=uint64_t(static_cast<unsigned char>(data[at++]))<<(i*8);
    return true;
}
uint32_t crc32(const std::string &data) {
    uint32_t crc=0xffffffffU;
    for (const unsigned char byte:data) {
        crc^=byte;
        for (unsigned bit=0;bit<8;++bit)
            crc=(crc>>1)^((crc&1)?0xedb88320U:0);
    }
    return crc^0xffffffffU;
}
size_t encodedBytes(const Record &record) {
    if (record.payload.size()>std::numeric_limits<size_t>::max()-recordHeaderBytes)
        return std::numeric_limits<size_t>::max();
    return recordHeaderBytes+record.payload.size();
}
bool writeAll(int fd,const char *data,size_t size) {
    while (size) {
        const auto n=write(fd,data,size);
        if (n<0 && errno==EINTR) continue;
        if (n<=0) return false;
        data+=n;
        size-=size_t(n);
    }
    return true;
}
bool readAll(int fd,std::string &data) {
    char buffer[8192];
    for (;;) {
        const auto n=read(fd,buffer,sizeof(buffer));
        if (n<0 && errno==EINTR) continue;
        if (n<0) return false;
        if (!n) return true;
        data.append(buffer,size_t(n));
    }
}
std::string hex64(uint64_t value) {
    char text[17];
    std::snprintf(text,sizeof(text),"%016llx",static_cast<unsigned long long>(value));
    return text;
}
uint64_t fnv1a(const std::string &text) {
    uint64_t value=1469598103934665603ULL;
    for (const unsigned char byte:text) {
        value^=byte;
        value*=1099511628211ULL;
    }
    return value;
}
bool safeDirectory(const std::string &directory,std::string &error) {
    if (directory.empty()) {error="spool 目录为空";return false;}
    std::error_code ec;
    std::filesystem::create_directories(directory,ec);
    if (ec) {error="无法创建 spool 目录";return false;}
    struct stat info{};
    if (lstat(directory.c_str(),&info)<0 || !S_ISDIR(info.st_mode)) {
        error="spool 路径不是目录";return false;
    }
    if (chmod(directory.c_str(),0700)<0) {error="无法设置 spool 目录权限";return false;}
    return true;
}

bool readExact(int fd,void *buffer,size_t size,off_t offset) {
    auto *bytes=static_cast<unsigned char *>(buffer);
    while (size) {
        const auto n=pread(fd,bytes,size,offset);
        if (n<0 && errno==EINTR) continue;
        if (n<=0) return false;
        bytes+=n;
        size-=size_t(n);
        offset+=n;
    }
    return true;
}

bool parseIdentity(const std::string &text,Identity &identity) {
    std::array<std::string,5> fields;
    size_t begin=0;
    for (size_t i=0;i<fields.size();++i) {
        const auto end=text.find('\n',begin);
        if (i+1<fields.size() && end==std::string::npos) return false;
        fields[i]=text.substr(begin,end==std::string::npos?std::string::npos:end-begin);
        begin=end==std::string::npos?text.size():end+1;
    }
    if (begin!=text.size() || fields[0].empty() || fields[1].empty() ||
        fields[2].empty() || fields[3].empty() || fields[4].empty()) return false;
    try {
        size_t end=0;
        identity.pid=std::stoull(fields[0],&end);
        if (end!=fields[0].size() || !identity.pid) return false;
    } catch (...) { return false; }
    identity.startTicks=std::move(fields[1]);
    identity.bootId=std::move(fields[2]);
    identity.buildId=std::move(fields[3]);
    identity.sessionNonce=std::move(fields[4]);
    return true;
}

bool sameInstance(const Identity &wanted,const Identity &found) {
    return wanted.pid==found.pid && wanted.startTicks==found.startTicks &&
        wanted.bootId==found.bootId && wanted.buildId==found.buildId &&
        (wanted.sessionNonce.empty() || wanted.sessionNonce==found.sessionNonce);
}
}

std::string SpoolStore::identityText(const Identity &identity) {
    return std::to_string(identity.pid)+'\n'+identity.startTicks+'\n'+identity.bootId+'\n'+
        identity.buildId+'\n'+identity.sessionNonce;
}

std::string SpoolStore::fileName(const Identity &identity) {
    return "condition-"+hex64(fnv1a(identityText(identity)))+".ewsp";
}

bool SpoolStore::fail(std::string *error,const std::string &message) const {
    if (error) *error=message;
    return false;
}

bool SpoolStore::open(const Config &config,std::string *error) {
    ready_=false;
    records_.clear();
    recordBytes_=0;
    if (!config.maxBytes || !config.maxSegments)
        return fail(error,"spool 容量必须大于零");
    if (config.identity.pid==0 || config.identity.startTicks.empty() ||
        config.identity.bootId.empty() || config.identity.buildId.empty() ||
        config.identity.sessionNonce.empty())
        return fail(error,"spool 进程身份不完整");
    std::string directoryError;
    if (!safeDirectory(config.directory,directoryError)) return fail(error,directoryError);
    config_=config;
    identityText_=identityText(config.identity);
    path_=config.directory+'/'+fileName(config.identity);
    ready_=true;
    if (!reload(error)) {ready_=false;return false;}
    return true;
}

bool SpoolStore::reload(std::string *error) {
    records_.clear();
    recordBytes_=0;
    const int fd=::open(path_.c_str(),O_RDONLY|O_CLOEXEC|O_NOFOLLOW);
    if (fd<0) {
        if (errno!=ENOENT) return fail(error,"无法读取 spool 文件");
        return rewrite({},error);
    }
    struct stat info{};
    if (fstat(fd,&info)<0 || !S_ISREG(info.st_mode) ||
        (info.st_mode&0777)!=0600) {
        close(fd); return fail(error,"spool 文件类型或权限无效");
    }
    std::string data;
    const bool readOk=readAll(fd,data);
    close(fd);
    if (!readOk) return fail(error,"读取 spool 文件失败");
    if (data.size()<headerBytes || std::memcmp(data.data(),magic,8)!=0)
        return fail(error,"spool 文件头无效");
    size_t at=8;
    uint32_t fileVersion=0,identityLength=0;
    if (!get32(data,at,fileVersion) || !get32(data,at,identityLength) ||
        fileVersion!=version || identityLength>data.size()-at)
        return fail(error,"spool 文件版本无效");
    if (data.compare(at,identityLength,identityText_)!=0)
        return fail(error,"spool 文件身份不匹配");
    at+=identityLength;
    if (at>config_.maxBytes) return fail(error,"spool 文件超过容量上限");
    uint64_t previous=0;
    while (at<data.size()) {
        const size_t start=at;
        uint32_t payloadLength=0,checksum=0;
        uint64_t ordinal=0,timestamp=0;
        if (!get32(data,at,payloadLength) || !get64(data,at,ordinal) ||
            !get64(data,at,timestamp) || !get32(data,at,checksum))
            return fail(error,"spool 记录头不完整");
        if (!payloadLength || payloadLength>maxPayload || payloadLength>data.size()-at)
            return fail(error,"spool 记录长度无效");
        std::string payload=data.substr(at,payloadLength);
        at+=payloadLength;
        if (crc32(payload)!=checksum || (previous && ordinal<=previous))
            return fail(error,"spool 记录校验失败");
        previous=ordinal;
        records_.push_back({ordinal,timestamp,std::move(payload)});
        recordBytes_+=at-start;
        if (recordBytes_>config_.maxBytes) return fail(error,"spool 记录超过容量上限");
    }
    if (records_.size()>config_.maxSegments) return fail(error,"spool 记录数量超过上限");
    return true;
}

bool SpoolStore::rewrite(const std::vector<Record> &records,std::string *error) {
    std::string header(magic,8);
    put32(header,version);
    put32(header,static_cast<uint32_t>(identityText_.size()));
    header+=identityText_;
    if (header.size()>config_.maxBytes) return fail(error,"spool 身份头超过容量上限");
    std::string temp;
    int fd=-1;
    for (unsigned attempt=0;attempt<100 && fd<0;++attempt) {
        temp=path_+".tmp."+std::to_string(static_cast<long long>(getpid()))+'.'+std::to_string(attempt);
        fd=::open(temp.c_str(),O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC|O_NOFOLLOW,0600);
        if (fd<0 && errno!=EEXIST) return fail(error,"无法创建 spool 临时文件");
    }
    if (fd<0) return fail(error,"无法创建 spool 临时文件");
    bool ok=fchmod(fd,0600)==0 && writeAll(fd,header.data(),header.size());
    size_t total=header.size();
    for (const auto &record:records) {
        const size_t recordSize=encodedBytes(record);
        if (!ok || record.payload.empty() || record.payload.size()>maxPayload ||
            recordSize>config_.maxBytes || total>config_.maxBytes-recordSize) {
            ok=false;
            break;
        }
        std::string disk;
        disk.reserve(recordSize);
        put32(disk,static_cast<uint32_t>(record.payload.size()));
        put64(disk,record.ordinal);
        put64(disk,record.timestampNs);
        put32(disk,crc32(record.payload));
        disk+=record.payload;
        ok=writeAll(fd,disk.data(),disk.size());
        total+=disk.size();
    }
    if (ok) ok=fdatasync(fd)==0;
    const int closeResult=close(fd);
    if (!ok || closeResult<0 || rename(temp.c_str(),path_.c_str())<0) {
        unlink(temp.c_str());
        return fail(error,"写入 spool 文件失败");
    }
    chmod(path_.c_str(),0600);
    return true;
}

bool SpoolStore::append(uint64_t timestampNs,const std::string &payload,std::string *error) {
    if (!ready_) return fail(error,"spool 尚未打开");
    if (payload.empty() || payload.size()>maxPayload)
        return fail(error,"spool 载荷长度无效");
    std::vector<Record> next=records_;
    if (!next.empty() && next.back().ordinal==std::numeric_limits<uint64_t>::max())
        return fail(error,"spool 序号耗尽");
    const uint64_t ordinal=next.empty()?1:next.back().ordinal+1;
    next.push_back({ordinal,timestampNs,payload});
    size_t total=0;
    for (const auto &record:next) {
        const size_t recordSize=encodedBytes(record);
        if (recordSize>std::numeric_limits<size_t>::max()-total) {
            total=std::numeric_limits<size_t>::max();
            break;
        }
        total+=recordSize;
    }
    const size_t identityHeaderSize=identityText_.size()>std::numeric_limits<size_t>::max()-headerBytes
        ? std::numeric_limits<size_t>::max() : headerBytes+identityText_.size();
    while (next.size()>config_.maxSegments ||
           identityHeaderSize>config_.maxBytes || total>config_.maxBytes-identityHeaderSize) {
        if (next.empty()) return fail(error,"spool 载荷超过容量上限");
        const size_t firstSize=encodedBytes(next.front());
        if (total<firstSize) total=0;
        else total-=firstSize;
        next.erase(next.begin());
    }
    if (!rewrite(next,error)) return false;
    records_=std::move(next);
    recordBytes_=total;
    return true;
}

bool SpoolStore::list(std::vector<Record> &records,std::string *error) const {
    records.clear();
    if (!ready_) return fail(error,"spool 尚未打开");
    records=records_;
    return true;
}

bool SpoolStore::read(uint64_t afterOrdinal,size_t limit,size_t maxBytes,Page &page,
                      std::string *error) const {
    page={};
    if (!ready_) return fail(error,"spool 尚未打开");
    if (!limit || !maxBytes) return fail(error,"spool 分页上限必须大于零");
    for (const auto &record:records_) {
        if (record.ordinal<=afterOrdinal) continue;
        const auto size=encodedBytes(record);
        if (!page.records.empty() && (page.records.size()>=limit ||
                                      page.bytes+size>maxBytes)) {
            page.hasMore=true;
            page.nextOrdinal=page.records.back().ordinal;
            break;
        }
        if (page.records.empty() && size>maxBytes)
            return fail(error,"单条 spool 记录超过分页上限");
        page.records.push_back(record);
        page.bytes+=size;
        page.nextOrdinal=record.ordinal;
    }
    if (!page.hasMore) {
        const uint64_t cursor=page.records.empty()?afterOrdinal:page.nextOrdinal;
        page.hasMore=std::any_of(records_.begin(),records_.end(),
            [&](const Record &record){return record.ordinal>cursor;});
    }
    return true;
}

bool SpoolStore::clear(std::string *error) {
    if (!ready_) return fail(error,"spool 尚未打开");
    if (!rewrite({},error)) return false;
    records_.clear();
    recordBytes_=0;
    return true;
}

bool SpoolStore::discover(const std::string &directory,const Identity &identity,
                          std::vector<Discovery> &results,std::string *error) {
    results.clear();
    if (identity.pid==0 || identity.startTicks.empty() || identity.bootId.empty() ||
        identity.buildId.empty()) {
        if (error) *error="发现身份不完整";
        return false;
    }
    std::string directoryError;
    if (!safeDirectory(directory,directoryError)) {
        if (error) *error=directoryError;
        return false;
    }
    const int fd=::open(directory.c_str(),O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW);
    if (fd<0) {
        if (error) *error="无法打开 spool 目录";
        return false;
    }
    DIR *raw=fdopendir(fd);
    if (!raw) {
        close(fd);
        if (error) *error="无法枚举 spool 目录";
        return false;
    }
    std::unique_ptr<DIR,int(*)(DIR*)> entries(raw,closedir);
    constexpr std::string_view prefix="condition-";
    constexpr std::string_view suffix=".ewsp";
    for (;;) {
        errno=0;
        const auto *entry=readdir(entries.get());
        if (!entry) {
            if (errno) {
                if (error) *error="枚举 spool 目录失败";
                return false;
            }
            break;
        }
        const std::string name=entry->d_name;
        if (name.size()<=prefix.size()+suffix.size() ||
            name.compare(0,prefix.size(),prefix)!=0 ||
            name.compare(name.size()-suffix.size(),suffix.size(),suffix)!=0)
            continue;
        const int file=openat(fd,name.c_str(),O_RDONLY|O_CLOEXEC|O_NOFOLLOW);
        if (file<0) continue;
        struct stat info{};
        const bool regular=fstat(file,&info)==0 && S_ISREG(info.st_mode) &&
            (info.st_mode&0777)==0600;
        if (!regular) {close(file);continue;}
        char fixed[16];
        if (!readExact(file,fixed,sizeof(fixed),0) ||
            std::memcmp(fixed,magic,8)!=0) {close(file);continue;}
        size_t at=8;
        const std::string header(fixed,sizeof(fixed));
        uint32_t fileVersion=0,identityLength=0;
        if (!get32(header,at,fileVersion) || !get32(header,at,identityLength) ||
            fileVersion!=version || identityLength==0 || identityLength>4096 ||
            uint64_t(sizeof(fixed))+identityLength>uint64_t(info.st_size)) {
            close(file);continue;
        }
        std::string text(identityLength,'\0');
        const bool headerOk=readExact(file,text.data(),text.size(),off_t(sizeof(fixed)));
        close(file);
        Identity found;
        if (!headerOk || !parseIdentity(text,found) || !sameInstance(identity,found)) continue;
        Discovery item;
        item.identity=std::move(found);
        item.name=name;
        item.bytes=uint64_t(info.st_size);
        item.modifiedNs=uint64_t(info.st_mtim.tv_sec)*1000000000ULL+
            uint64_t(info.st_mtim.tv_nsec);
        item.hasRecords=uint64_t(info.st_size)>uint64_t(sizeof(fixed))+identityLength;
        results.push_back(std::move(item));
    }
    std::sort(results.begin(),results.end(),[](const Discovery &a,const Discovery &b) {
        if (a.modifiedNs!=b.modifiedNs) return a.modifiedNs>b.modifiedNs;
        return a.name<b.name;
    });
    return true;
}

} // namespace embwave::spool
