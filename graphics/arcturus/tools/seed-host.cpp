// SPDX-License-Identifier: MIT
// Linux host only. Share the engine's real keys, compiler and serializers.
#include "seed-compiler.inc"
#include "arcturus-engine/metallib.hpp"
#include <algorithm>
#include <fstream>
#include <iostream>
#include <cstdlib>
#include <cstring>
#include <iomanip>
#include <malloc.h>
#include <sstream>

// What a second machine may do otherwise with the same program. --disturb 1 compiles a request under other conditions:
// whatever memory nobody initialised holds another value, blocks lie elsewhere, and a list handed to the C library's
// sort comes in backwards, so that elements its comparison calls equal leave it in another order (glibc keeps their
// order, Apple's library promises nothing). A record that changes with any of it cannot stand for the phone's.
namespace {
bool disturbed = false;

template <class Compare> void sortElements(void* base, size_t n, size_t size, Compare compare) {
    if (n < 2 || !size) return;
    auto at = static_cast<char*>(base);
    const std::vector<char> from(at, at + n * size);
    std::vector<size_t> order(n);
    for (size_t i = 0; i < n; ++i) order[i] = disturbed ? n - 1 - i : i;
    std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
        return compare(&from[a * size], &from[b * size]) < 0;
    });
    for (size_t i = 0; i < n; ++i) memcpy(at + i * size, &from[order[i] * size], size);
}

constexpr int kGarbage = 0x5b;   // (glibc hands out memory filled with its complement)

__attribute__((noinline)) void soilStack() {
    char space[4 << 20];
    memset(space, kGarbage, sizeof space);
    __asm__ volatile("" : : "r"(space) : "memory");
}

void disturb() {
    disturbed = true;
    mallopt(M_PERTURB, kGarbage);
    mallopt(M_MMAP_THRESHOLD, 4096);
    for (unsigned i = 0; i < 200; ++i) {
        void* p = malloc(16 + 40 * i);
        __asm__ volatile("" : : "r"(p) : "memory");
        if (i % 3) free(p);
    }
    soilStack();
}
}
// The linker prefers these to the library's: every sort of Mesa's passes comes here.
extern "C" void qsort(void* base, size_t n, size_t size, int (*compare)(const void*, const void*)) {
    sortElements(base, n, size, compare);
}
extern "C" void qsort_r(void* base, size_t n, size_t size, int (*compare)(const void*, const void*, void*), void* arg) {
    sortElements(base, n, size, [&](const void* a, const void* b) { return compare(a, b, arg); });
}

namespace arcturus::engine {
namespace {
std::string hexBytes(const uint8_t* p, size_t n) {
    std::string s;
    const char hex[] = "0123456789abcdef";
    for (size_t i=0;i<n;++i) { s.push_back(hex[p[i]>>4]); s.push_back(hex[p[i]&15]); }
    return s;
}
uint64_t fingerprint(const uint8_t* p,size_t n) {
    uint64_t h=0xcbf29ce484222325ull;
    for (size_t i=0;i<n;++i) h=(h^p[i])*0x100000001b3ull;
    return h;
}
std::vector<uint8_t> file(const char* path) {
    std::ifstream f(path,std::ios::binary|std::ios::ate);
    if (!f || f.tellg()<=0 || f.tellg()>256*1024*1024) throw std::runtime_error("input size");
    std::vector<uint8_t> bytes(size_t(f.tellg()));
    f.seekg(0);
    if (!f.read(reinterpret_cast<char*>(bytes.data()),bytes.size())) throw std::runtime_error("input read");
    return bytes;
}
// A pipeline library or an archive can contain several MTLB images.
// Keep offsets relative to the original file. Do not pass native GPU
// binary payloads to the AIR front end.
bool indexImage(const std::vector<uint8_t>& bytes, size_t at, size_t length) {
    auto data=bytes.data()+at;
    MetalLibrary lib;
    if (!lib.parse(data,length)) return false;
    bool found=false;
    for (auto& f:lib.functions()) {
        const uint8_t* bc=nullptr;
        uint64_t n=0;
        if (!lib.bitcode(f,&bc,&n) || n < 4 || memcmp(bc,"BC\xc0\xde",4) || f.name.empty()) continue;
        found=true;
        std::string name=hexBytes(reinterpret_cast<const uint8_t*>(f.name.data()),f.name.size());
        const uint8_t *plain=bc;
        auto emit=[&](const uint8_t *bc,uint64_t n){
            std::cout<<unsigned(f.type)<<" "<<name<<" "<<(bc-bytes.data())<<" "<<n<<" "<<std::hex<<fingerprint(bc,n)<<std::dec;
            if (f.type<2) std::cout<<" "<<stageCacheName(bc,n,{},0,nullptr,1).substr(1);
            if (f.type==2) {
                for (bool split:{false,true}) std::cout<<" "<<kernelCacheName(bc,n,{},nullptr,split).substr(1);
            }
            std::cout<<"\n";
        };
        emit(bc,n);
        // bitcodeData can include the wrapper and/or alignment bytes. Preserve
        // each real subspan for the full-key check, even in a universal file.
        size_t limit=std::min<size_t>(4096,bc-data);
        for(size_t d=16;d<=limit;d+=4) {
            auto m=plain-d;
            if (memcmp(m,"\xde\xc0\x17\x0b",4) || size_t(m[8]+(m[9]<<8))!=d || d+n>f.moduleSize || f.moduleSize>size_t(data+length-m)) continue;
            emit(m,f.moduleSize);
            if(f.moduleSize!=d+n) { emit(m,d+n); emit(plain,f.moduleSize-d); }
            break;
        }
    }
    return found;
}

int indexLib(const char* path) {
    auto bytes=file(path);
    if (bytes.size()<4) return 2;
    if (!memcmp(bytes.data(),"MTLB",4)) return indexImage(bytes,0,bytes.size()) ? 0 : 2;
    bool found=false;
    for (size_t at=0; at+88<=bytes.size();) {
        if (memcmp(bytes.data()+at,"MTLB",4)) { ++at; continue; }
        uint64_t length=0;
        for (unsigned i=0;i<8;++i) length |= uint64_t(bytes[at+16+i]) << (8*i);
        if (length<88 || length>bytes.size()-at) { ++at; continue; }
        if (indexImage(bytes,at,length)) {
            found=true;
            at+=length;
        } else ++at;
    }
    // Some older universal files do not report a slice length in MTLB.
    if (!found) found=indexImage(bytes,0,bytes.size());
    return found ? 0 : 2;
}
uint64_t number(std::istream& in, uint64_t limit=UINT32_MAX) {
    std::string s;
    if (!(in>>s) || s.size()>20 || s.find_first_not_of("0123456789")!=std::string::npos)
        throw std::runtime_error("integer");
    uint64_t v=std::stoull(s);
    if (v>limit) throw std::runtime_error("bound");
    return v;
}
FunctionConstants assignments(std::istream& in) {
    FunctionConstants result(number(in,4096));
    for (auto& v:result) {
        v.index=number(in);
        v.bits=number(in,UINT64_MAX);
        for (auto& lo:v.more) lo=number(in,UINT64_MAX);
    }
    return result;
}
std::vector<uint8_t> module(std::istream& in) {
    std::string path;
    size_t off=number(in), len=number(in);
    if (!std::getline(in >> std::ws,path) || !len) throw std::runtime_error("module");
    auto data=file(path.c_str());
    if (off>data.size() || len>data.size()-off) throw std::runtime_error("extent");
    return {data.begin()+off,data.begin()+off+len};
}
int replay(bool generate, const char* dir) {
    std::istream& in=std::cin;
    std::string kind;
    in>>kind;
    auto data=module(in);
    const uint8_t* p=data.data();
    size_t n=data.size();
    auto c=assignments(in);
    std::vector<LinkedFunction> links(number(in,256));
    for (auto& l:links) {
        l.scoped=number(in,1);
        l.constants=assignments(in);
        in>>l.name;
        l.bitcode=module(in);
    }
    LinkedScope scope(std::move(links));
    std::string why,name;
    if (generate && (!dir || !dir[0])) return 2;
    if (generate) setenv("ARCTURUS_ENGINE_CACHE",dir,1);
    if (kind=="S") {
        const unsigned ibo=number(in,255), samples=number(in,4);
        KnownBuffer b;
        b.binding=number(in,255);
        b.bytes.resize(number(in,256));
        b.fold.resize(number(in,256));
        for (auto& x:b.bytes) x=number(in,255);
        for (auto& x:b.fold) x=number(in,1);
        if ((!b.fold.empty() && b.bytes.size()!=b.fold.size()) || (samples!=1 && samples!=2 && samples!=4)) return 2;
        KnownBuffer *k=b.bytes.empty()?nullptr:&b;
        name=stageCacheName(p,n,c,ibo,k,samples);
        if (generate && !compileStage(p,n,&why,c,ibo,k,samples)) return 3;
        // (the engine must take its own record back: one it refuses is compiled on the phone every time)
        if (generate && !stageCacheLoad(dir+name,false)) return 5;
    } else if (kind=="K") {
        bool split=number(in,1), has=number(in,1);
        KernelStageInput desc;
        if (has) {
            desc.indexType=number(in);
            desc.indexBufferIndex=number(in);
            desc.attributes.resize(number(in,31));
            for (auto& a:desc.attributes) {
                a.location=number(in); a.format=number(in); a.offset=number(in); a.bufferIndex=number(in);
            }
            desc.layouts.resize(number(in,31));
            for (auto& a:desc.layouts) {
                a.bufferIndex=number(in); a.stride=number(in); a.stepFunction=number(in); a.stepRate=number(in);
            }
        }
        StageInScope inputs(has?&desc:nullptr);
        name=kernelCacheName(p,n,c,has?&desc:nullptr,split);
        if (generate && !compileAir(p,n,&why,c,split)) return 3;
        if (generate && !kernelCacheLoad(dir+name,false,split)) return 5;
    } else if (kind=="F") {
        uint32_t binding=number(in,255),length=number(in,256);
        if (!length) return 2;
        uint64_t h=fingerprint(p,n);
        auto mix=[&](uint64_t v){h=(h^v)*0x100000001b3ull;};
        for(auto& v:c){mix(v.index);mix(v.bits);}
        mix(binding); mix(length);
        for(const char* b=compilerBuild();*b;++b) mix(uint8_t(*b));
        char out[80];
        snprintf(out,sizeof(out),"/%08x-fold-%016llx.stage",stageCacheGen(),(unsigned long long)h);
        name=out;
        if (generate) {
            std::vector<uint8_t> mask;
            if (!knownBufferControlBytes(p,n,c,binding,length,&mask,&why) || mask.size()!=length) return 3;
            std::ofstream f(std::string(dir)+name,std::ios::binary);
            if (!f.write((const char*)mask.data(),mask.size())) return 4;
        }
    } else return 2;
    in>>std::ws;
    if (!in.eof() || name.empty()) return 2;
    std::cout<<name.substr(1)<<"\n";
    return 0;
}
int describe() {
    std::string path;
    while (std::getline(std::cin,path)) {
        std::string name;
        if (path.find(".stage")!=std::string::npos) {
            auto s=stageCacheLoad(path,false);
            if (s) name=s->name;
        } else {
            for (bool split:{false,true}) {
                auto k=kernelCacheLoad(path,false,split);
                if(k) name=k->name;
            }
        }
        std::cout<<hexBytes((const uint8_t*)name.data(),name.size())<<"\n";
    }
    return 0;
}
// Whether the fields the strict comparison leaves out (seed-replay.py: normalized) are where it takes them to be.
// Nothing else depends on the layout of Kernel: a later engine may add to it.
constexpr bool strictSpan() {
#if SEED_HAS_ISAM && SEED_HAS_BYTES
    return offsetof(Kernel, isamBuffer) == 1056 && sizeof(Kernel::isamBuffer) == 32 && offsetof(Kernel, byteSlots) == 1088 &&
           sizeof(Kernel) == 1096 && offsetof(Stage, k) == 0;
#elif SEED_HAS_ISAM
    return offsetof(Kernel, isamBuffer) == 1056 && sizeof(Kernel) == 1088 && offsetof(Stage, k) == 0;
#else
    return true;
#endif
}
// A test worker shows what --disturb does to equal elements and to memory nobody wrote.
int disturbTest() {
    int v[] = {20, 10, 21, 11};
    qsort(v, 4, sizeof v[0], [](const void* a, const void* b) { return *(const int*)a / 10 - *(const int*)b / 10; });
    auto p = static_cast<volatile unsigned char*>(malloc(200));
    printf("%d %d %d %d %02x\n", v[0], v[1], v[2], v[3], p[100]);
    return 0;
}
int command(int argc, char** argv) {
    const std::string op=argc>1?argv[1]:"";
    if (op=="info") {
        printf("%08x %s %zu %zu %zu %zu\n",stageCacheGen(),compilerBuild(),sizeof(Stage),sizeof(Kernel),sizeof(CompiledKernel),sizeof(Sampler));
        return 0;
    }
    if (op=="span" && argc==2) return strictSpan() ? 0 : 4;
    if (op=="disturb-test" && argc==2 && !strcmp(compilerBuild(), "host-tests-only")) return disturbTest();
    if (op=="describe" && argc==2) return describe();
    if (op=="emit" && argc==3) return replay(true,argv[2]);
    if ((op=="capture-test" || op=="capture-air-test") && argc==3 && !strcmp(compilerBuild(), "host-tests-only")) {
        if (op=="capture-air-test") setenv("ARCTURUS_ENGINE_RECIPE_AIR","SystemCheck",1);
        else unsetenv("ARCTURUS_ENGINE_RECIPE_AIR");
        setenv("ARCTURUS_ENGINE_RECIPE","1",1);
        return replay(true,argv[2]);
    }
    if (op=="key" && argc==2) return replay(false,"");
    if (op=="index" && argc==3) return indexLib(argv[2]);
    return 2;
}
}
}
// A build may bake in a phone profile. Each invocation may select
// another profile, without changing the target compiler stamp.
#ifndef SEED_APPLE3
#define SEED_APPLE3 0
#define SEED_GPU_ICB 0
#endif
int main(int argc,char** argv) {
    bool apple3 = SEED_APPLE3, icb = SEED_GPU_ICB, seenA = false, seenI = false, other = false, seenD = false;
#if SEED_HAS_ISAM
    bool isam = false, seenS = false;
#endif
    while (argc > 1 && !strncmp(argv[1], "--", 2)) {
        if (argc < 3 || (strcmp(argv[2], "1") && strcmp(argv[2], "0"))) return 2;
        if (!strcmp(argv[1], "--apple3") && !seenA) {
            apple3 = argv[2][0] == '1';
            seenA = true;
        } else if (!strcmp(argv[1], "--icb-gpu") && !seenI) {
            icb = argv[2][0] == '1';
            seenI = true;
        } else if (!strcmp(argv[1], "--disturb") && !seenD) {
            other = argv[2][0] == '1';
            seenD = true;
#if SEED_HAS_ISAM
        } else if (!strcmp(argv[1], "--isam-ssbo") && !seenS) {
            isam = argv[2][0] == '1';
            seenS = true;
#endif
        } else return 2;
        argc -= 2;
        argv += 2;
    }
    arcturus::engine::compilerSetApple3(apple3);
    arcturus::engine::compilerSetGpuIcb(icb);
#if SEED_HAS_ISAM
    arcturus::engine::compilerSetIsamSsbo(isam);
#endif
    setenv("ARCTURUS_ENGINE_SPLIT_LOCALS","1",1);
    setenv("ARCTURUS_ENGINE_LISTING","0",1);
    setenv("ARCTURUS_ENGINE_CACHE","/dev/null",1);
    if (other) disturb();
    try { return arcturus::engine::command(argc,argv); }
    catch (...) { return 2; }
}
