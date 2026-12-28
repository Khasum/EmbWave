#include "spool_store.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>
#include <unistd.h>

using embwave::spool::Config;
using embwave::spool::Identity;
using embwave::spool::SpoolStore;

namespace {
using Clock=std::chrono::steady_clock;

struct Options {
    size_t records=16;
    size_t payloadBytes=256;
};

size_t positive(const std::string &text,const char *name,size_t max) {
    size_t end=0;
    unsigned long long value=0;
    try { value=std::stoull(text,&end); }
    catch (...) { throw std::runtime_error(std::string(name)+" must be a positive integer"); }
    if (!value || end!=text.size() || value>max)
        throw std::runtime_error(std::string(name)+" is outside the allowed range");
    return static_cast<size_t>(value);
}

Options parse(int argc,char **argv) {
    Options result;
    for (int i=1;i<argc;++i) {
        const std::string arg=argv[i];
        if (arg=="--records" && i+1<argc)
            result.records=positive(argv[++i],"--records",4096);
        else if (arg=="--payload-bytes" && i+1<argc)
            result.payloadBytes=positive(argv[++i],"--payload-bytes",64*1024*1024);
        else if (arg=="--help") {
            std::cout<<"spool_store_benchmark [--records N] [--payload-bytes N]\\n";
            std::exit(0);
        } else throw std::runtime_error("unknown argument: "+arg);
    }
    return result;
}

uint64_t percentile(std::vector<uint64_t> values,double fraction) {
    if (values.empty()) return 0;
    std::sort(values.begin(),values.end());
    const auto index=static_cast<size_t>(fraction*double(values.size()-1));
    return values[index];
}

std::string temporaryDirectory() {
    std::string pattern=(std::filesystem::temp_directory_path()/"embwave-spool-benchmark-XXXXXX").string();
    std::vector<char> writable(pattern.begin(),pattern.end());
    writable.push_back('\0');
    if (!mkdtemp(writable.data())) throw std::runtime_error("cannot create temporary directory");
    return writable.data();
}
}

int main(int argc,char **argv) {
    try {
        const auto options=parse(argc,argv);
        const auto directory=temporaryDirectory();
        try {
            Config config;
            config.directory=directory;
            config.identity=Identity{static_cast<uint64_t>(getpid()),"benchmark-start","benchmark-boot",
                                    "benchmark-build","benchmark-session"};
            config.maxBytes=64*1024*1024;
            config.maxSegments=options.records+1;
            SpoolStore store;
            std::string error;
            if (!store.open(config,&error)) throw std::runtime_error("open failed: "+error);
            const std::string payload(options.payloadBytes,'x');
            std::vector<uint64_t> samples;
            samples.reserve(options.records);
            uint64_t total=0;
            for (size_t i=0;i<options.records;++i) {
                const auto started=Clock::now();
                if (!store.append(1000000000ULL+i,payload,&error))
                    throw std::runtime_error("append failed: "+error);
                const auto elapsed=std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now()-started).count();
                samples.push_back(static_cast<uint64_t>(elapsed));
                total+=static_cast<uint64_t>(elapsed);
            }
            std::cout<<"{\"type\":\"spool_store_benchmark\",\"schema\":1"
                     <<",\"records\":"<<options.records
                     <<",\"payloadBytes\":"<<options.payloadBytes
                     <<",\"p50Ns\":"<<percentile(samples,0.50)
                     <<",\"p99Ns\":"<<percentile(samples,0.99)
                     <<",\"maxNs\":"<<*std::max_element(samples.begin(),samples.end())
                     <<",\"totalNs\":"<<total
                     <<",\"finalSegments\":"<<store.size()
                     <<",\"finalBytes\":"<<store.bytes()
                     <<",\"status\":\"ok\"}\n";
        } catch (...) {
            std::error_code ignored;
            std::filesystem::remove_all(directory,ignored);
            throw;
        }
        std::error_code ignored;
        std::filesystem::remove_all(directory,ignored);
        return 0;
    } catch (const std::exception &error) {
        std::cerr<<"spool_store_benchmark: "<<error.what()<<'\n';
        return 1;
    }
}
