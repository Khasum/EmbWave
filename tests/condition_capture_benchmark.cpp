#include "condition_capture.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <numeric>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

using namespace embwave::point;

namespace {
using Clock=std::chrono::steady_clock;

struct Options {
    uint64_t durationMs=1000;
    std::string output;
};

uint64_t positiveNumber(const std::string &text,const char *name) {
    size_t end=0;
    uint64_t value=0;
    try { value=std::stoull(text,&end); }
    catch (...) { throw std::runtime_error(std::string(name)+" must be a positive integer"); }
    if (!value || end!=text.size())
        throw std::runtime_error(std::string(name)+" must be a positive integer");
    return value;
}

Options parse(int argc,char **argv) {
    Options options;
    for (int i=1;i<argc;++i) {
        const std::string arg=argv[i];
        if (arg=="--duration-ms" && i+1<argc)
            options.durationMs=positiveNumber(argv[++i],"--duration-ms");
        else if (arg=="--output" && i+1<argc)
            options.output=argv[++i];
        else if (arg=="--help") {
            std::cout<<"condition_capture_benchmark [--duration-ms N] [--output FILE]\\n";
            std::exit(0);
        } else throw std::runtime_error("unknown argument: "+arg);
    }
    if (options.durationMs>600000)
        throw std::runtime_error("--duration-ms is too large");
    return options;
}

bool hitAt(size_t index,int rate) {
    if (rate==0) return false;
    if (rate==100) return true;
    const size_t period=rate==1?100:10;
    return index%period==period-1;
}

uint64_t percentile(std::vector<uint64_t> values,double fraction) {
    if (values.empty()) return 0;
    std::sort(values.begin(),values.end());
    const auto index=static_cast<size_t>(fraction*double(values.size()-1));
    return values[index];
}

std::string payload(uint64_t ns,int fields,bool hit) {
    std::string result="[\""+std::to_string(ns)+"\",0,[";
    for (int i=0;i<fields;++i) {
        if (i) result+=',';
        result+=hit?"1":"0";
    }
    return result+"]]";
}

struct Result {
    int hz=0,fields=0,hitRate=0;
    uint64_t samples=0,expectedHits=0,triggers=0,segments=0,missing=0;
    uint64_t p50=0,p99=0,max=0,totalNs=0;
    size_t peakHistory=0;
    size_t peakHistoryBytes=0;
    uint64_t segmentSamples=0,wireBytes=0;
};

Result runCase(int hz,int fields,int hitRate,uint64_t durationMs) {
    const uint64_t samples=uint64_t(hz)*durationMs/1000;
    if (!samples) throw std::runtime_error("duration is too short for the selected rate");
    ConditionRule rule;
    rule.tag="benchmark";
    rule.fieldIndex=0;
    rule.comparator=ConditionComparator::Above;
    rule.threshold=0.5;
    rule.repeat=true;
    rule.historyCapacity=4096;
    rule.historyBytes=4*1024*1024;
    rule.segmentCapacity=65536;
    ConditionCapture capture;
    std::string error;
    if (!capture.configure(rule,{},&error) || !capture.arm(&error))
        throw std::runtime_error("configure failed: "+error);

    std::vector<std::string> payloads;
    payloads.reserve(static_cast<size_t>(samples));
    for (uint64_t i=0;i<samples;++i)
        payloads.push_back(payload(1000000000ULL+i*(1000000000ULL/uint64_t(hz)),fields,
                                   hitAt(static_cast<size_t>(i),hitRate)));

    Result result;
    result.hz=hz;result.fields=fields;result.hitRate=hitRate;result.samples=samples;
    std::vector<uint64_t> timings;
    timings.reserve(static_cast<size_t>(samples));
    for (uint64_t i=0;i<samples;++i) {
        const bool hit=fields && hitAt(static_cast<size_t>(i),hitRate);
        if (hit) ++result.expectedHits;
        const auto started=Clock::now();
        const auto segment=capture.push({
            1000000000ULL+i*(1000000000ULL/uint64_t(hz)),
            fields?std::optional<double>(hit?1.0:0.0):std::nullopt,
            payloads[static_cast<size_t>(i)]},&error);
        const auto elapsed=std::chrono::duration_cast<std::chrono::nanoseconds>(
            Clock::now()-started).count();
        timings.push_back(static_cast<uint64_t>(elapsed));
        result.totalNs+=static_cast<uint64_t>(elapsed);
        result.peakHistory=std::max(result.peakHistory,capture.historySize());
        result.peakHistoryBytes=std::max(result.peakHistoryBytes,capture.historyBytes());
        result.wireBytes+=payloads[static_cast<size_t>(i)].size();
        if (segment) {
            ++result.segments;
            result.segmentSamples+=segment->samples.size();
        }
        if (!error.empty()) throw std::runtime_error("push failed: "+error);
    }
    result.triggers=capture.triggerCount();
    result.missing=capture.missingConditions();
    result.p50=percentile(timings,0.50);
    result.p99=percentile(timings,0.99);
    result.max=*std::max_element(timings.begin(),timings.end());
    const uint64_t expectedMissing=fields?0:samples;
    if (result.triggers!=result.expectedHits || result.segments!=result.expectedHits ||
        result.missing!=expectedMissing || result.peakHistory>rule.historyCapacity ||
        result.peakHistoryBytes>rule.historyBytes || capture.completed()!=result.segments)
        throw std::runtime_error("inconsistent benchmark counters");
    return result;
}

void write(std::ostream &out,const Result &r) {
    out<<"{\"type\":\"case\",\"schema\":1,\"hz\":"<<r.hz
        <<",\"fields\":"<<r.fields<<",\"hitRatePct\":"<<r.hitRate
        <<",\"samples\":"<<r.samples<<",\"expectedHits\":"<<r.expectedHits
        <<",\"triggers\":"<<r.triggers<<",\"segments\":"<<r.segments
        <<",\"missingConditions\":"<<r.missing
        <<",\"historyPeak\":"<<r.peakHistory
        <<",\"historyBytesPeak\":"<<r.peakHistoryBytes
        <<",\"segmentSamples\":"<<r.segmentSamples
        <<",\"wireBytes\":"<<r.wireBytes
        <<",\"pushNs\":{\"p50\":"<<r.p50<<",\"p99\":"<<r.p99
        <<",\"max\":"<<r.max<<",\"total\":"<<r.totalNs<<"}}\n";
}
}

int main(int argc,char **argv) {
    try {
        const auto options=parse(argc,argv);
        std::ofstream file;
        std::ostream *output=&std::cout;
        if (!options.output.empty()) {
            file.open(options.output,std::ios::binary|std::ios::trunc);
            if (!file) throw std::runtime_error("cannot open output file");
            output=&file;
        }
        uint64_t cases=0,totalSamples=0,totalTriggers=0;
        for (const int hz:{1000,5000,10000})
            for (const int fields:{0,1,4,8})
                for (const int hitRate:{0,1,10,100}) {
                    const auto result=runCase(hz,fields,hitRate,options.durationMs);
                    write(*output,result);
                    ++cases;
                    totalSamples+=result.samples;
                    totalTriggers+=result.triggers;
                }
        *output<<"{\"type\":\"summary\",\"schema\":1,\"cases\":"<<cases
               <<",\"totalSamples\":"<<totalSamples
               <<",\"totalTriggers\":"<<totalTriggers
               <<",\"durationMs\":"<<options.durationMs
               <<",\"status\":\"ok\"}\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr<<"condition_capture_benchmark: "<<error.what()<<'\n';
        return 1;
    }
}
