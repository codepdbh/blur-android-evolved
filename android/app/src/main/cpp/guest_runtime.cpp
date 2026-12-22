#include "game_log.h"
#include "host_performance.h"
#include <initializer_list>
#include <set>
#include <arpa/inet.h>
#include <net/if.h>
#include <ifaddrs.h>
#include <random>
#include <condition_variable>
#include <exception>
#include "guest_runtime.h"
#include "android_resolution.h"
#include "guest_memory.h"
#include "guest_heap.h"
#include "runtime_log.h"
#include "frame_pacer.h"
#if defined(__ANDROID__) || defined(NFS_D3D9_BACKEND)
#include "d3d9_bridge.h"
#include "nfs_widescreen.h"
#include "game_profile.h"
#endif
#include <array>
#include <cmath>
#include <vector>
#include <map>
#include <memory>
#include <mutex>
#include <fstream>
#include <iterator>
#include <sstream>
#include <iomanip>
#include <algorithm>
#include <unordered_map>
#include <cctype>
#include <chrono>
#include <ctime>
#include <thread>
#include <atomic>
#include <unistd.h>
#include <pthread.h>
#include <dlfcn.h>
#include <dirent.h>
#include <csignal>
#include <sys/syscall.h>
#include <ucontext.h>
#include <filesystem>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <linux/futex.h>
#include <cerrno>
#include <deque>
#ifdef __ANDROID__
#include <aaudio/AAudio.h>
#endif
extern "C" {
#include "recomp_types.h"
#include "pe_format.h"
#include "nfs_runtime.h"

// The register file is per guest thread (recomp_cpu_t, GuestCpuScope below).
ptrdiff_t g_mem_base;
volatile int g_recomp_stripes[64<<4];
}

// Defined with guestDrivingControls; guest_modules.inc posts a notice for the player.
void postGuestNotice(const std::string& text);
namespace {
std::atomic<uint32_t> displayWidth{1280},displayHeight{720};
std::atomic<uint32_t> renderWidth{0},renderHeight{0};
std::atomic<unsigned> frameLimit{0};
std::string hex(uint32_t va) {
    std::ostringstream out; out << "0x" << std::hex << std::setw(8) << std::setfill('0') << va;
    return out.str();
}
struct GuestStop : std::runtime_error { using std::runtime_error::runtime_error; };
struct State {
    uint32_t eax{}, ecx{}, edx{}, esp{}, ebx{}, esi{}, edi{}, ebp{}, fs{}, gs{}, cur{};
    uint32_t flags[4]{}, mxcsr{0x1f80};
    uint16_t segments[6]{}, cw{0x027f};
    double st[8]{}; int top{RECOMP_X87_SLOTS/2};   // top: the window index, which is also TOP mod 8
    uint64_t mm[8]{}; V128 xmm[8]{};
    void save() {
        eax=g_eax; ecx=g_ecx; edx=g_edx; esp=g_esp; ebx=g_ebx; esi=g_esi; edi=g_edi; ebp=g_ebp;
        fs=g_fs_base; gs=g_gs_base; cur=g_cur_func; mxcsr=g_mxcsr;
        flags[0]=g_flag_k; flags[1]=g_flag_a; flags[2]=g_flag_b; flags[3]=g_flag_cf;
        segments[0]=g_seg_cs; segments[1]=g_seg_ds; segments[2]=g_seg_es;
        segments[3]=g_seg_fs; segments[4]=g_seg_gs; segments[5]=g_seg_ss;
        std::memcpy(st,g_st,sizeof st); top=g_fp_sp; cw=g_fpu_cw;
        std::memcpy(mm,g_mm,sizeof mm); std::memcpy(xmm,g_xmm,sizeof xmm);
    }
    void load() const {
        g_eax=eax; g_ecx=ecx; g_edx=edx; g_esp=esp; g_ebx=ebx; g_esi=esi; g_edi=edi; g_ebp=ebp;
        g_fs_base=fs; g_gs_base=gs; g_cur_func=cur; g_mxcsr=mxcsr;
        g_flag_k=flags[0]; g_flag_a=flags[1]; g_flag_b=flags[2]; g_flag_cf=flags[3];
        g_seg_cs=segments[0]; g_seg_ds=segments[1]; g_seg_es=segments[2];
        g_seg_fs=segments[3]; g_seg_gs=segments[4]; g_seg_ss=segments[5];
        g_fp_sp=top; std::memcpy(g_st,st,sizeof st); g_fpu_cw=cw;
        std::memcpy(g_mm,mm,sizeof mm); std::memcpy(g_xmm,xmm,sizeof xmm);
    }
};
struct Import { std::string name; recomp_func_t function{}; uint64_t calls{}; };
std::unique_ptr<GuestMemory> memory;
std::unique_ptr<GuestHeaps> heaps;
// The machine lock guards the HLE's tables. Lifted code never holds it: guest
// threads run in parallel on their own register files, and a native call takes
// the lock for its own short work (enterNative). It used to serialise the whole
// guest, one thread at a time; in a race the game's main thread then got about
// half of one core, whatever the phone.
using MachineMutex=std::mutex;
MachineMutex machine;
thread_local std::unique_lock<MachineMutex>* machineLease=nullptr;
thread_local uint32_t guestThreadId=1;
inline uint32_t guestThread(){return recomp_cpu->h_thread;}
inline void cpuRelax(){__asm__ volatile("yield");}
// Gives this host thread a guest register file and puts back what the host kept
// in the reserved register.
class GuestCpuScope{
    std::unique_ptr<recomp_cpu_t> cpu_{new recomp_cpu_t()};
    recomp_cpu_t* host_;
public:
    explicit GuestCpuScope(uint32_t thread):host_(recomp_cpu){
        cpu_->x_sp=RECOMP_X87_SLOTS/2;cpu_->x_cw=0x027f;cpu_->v_mxcsr=0x1f80;cpu_->h_thread=thread;
        guestThreadId=thread;recomp_cpu=cpu_.get();
    }
    ~GuestCpuScope(){recomp_cpu=host_;}
    GuestCpuScope(const GuestCpuScope&)=delete;GuestCpuScope& operator=(const GuestCpuScope&)=delete;
};
// Runs a scope without the machine lock when this thread holds it (guest
// callbacks, blocking host calls) and takes it back, also when unwinding.
class MachineReleased{
    bool held_;
public:
    MachineReleased():held_(machineLease&&machineLease->owns_lock()){if(held_)machineLease->unlock();}
    ~MachineReleased(){if(held_)machineLease->lock();}
    MachineReleased(const MachineReleased&)=delete;MachineReleased& operator=(const MachineReleased&)=delete;
};
class MachineHeld{
    bool taken_;
public:
    MachineHeld():taken_(!machineLease->owns_lock()){if(taken_)machineLease->lock();}
    ~MachineHeld(){if(taken_&&machineLease->owns_lock())machineLease->unlock();}
    MachineHeld(const MachineHeld&)=delete;MachineHeld& operator=(const MachineHeld&)=delete;
};
std::vector<Import> imports;
std::map<std::string,uint32_t> modules;
thread_local uint32_t lastError=0;
uint32_t imageBase{}, imageSize{}, entry{};
uint32_t resourceRva{},resourceSize{};
std::string hostGameRoot;
std::string guestLanguage="Spanish";
bool guestWidescreen=true;
// What checkGuestProgress looks at on every native call, side by side so that
// one load reads all four.
struct alignas(4) GuestAttention{std::atomic<bool> stop{false},paused{false},faulted{false},termination{false};
    bool any()const{return __atomic_load_n(reinterpret_cast<const uint32_t*>(this),__ATOMIC_RELAXED);}};
static_assert(sizeof(GuestAttention)==4);
GuestAttention attention;
std::atomic<bool>& stopRequested=attention.stop;
std::atomic<bool>& guestPaused=attention.paused;
std::chrono::steady_clock::time_point bootDeadline;
std::string guestThreadFault;std::atomic<bool>& guestFaulted=attention.faulted;
void setGuestThreadFault(const char* what){if(guestThreadFault.empty())guestThreadFault=what;guestFaulted=true;}
bool timerTestActive=false;std::vector<uint32_t> timerTestCalls;
constexpr uint32_t timerTestAddress=0x7b000010u;
uint32_t read32(uint32_t va);
// Stall diagnostics: where each guest thread last handed the machine over and
// what it was waiting for, dumped when the game stops presenting frames.
struct GuestThreadTrace {
    std::atomic<uint32_t> func{0},handle{0},esp{0};std::atomic<const char*> wait{nullptr};
    const recomp_cpu_t* cpu=nullptr;   // alive until forgetThreadTrace
    pid_t tid=gettid();
    // Native frames of a stuck thread, filled by its own signal handler.
    std::atomic<int> frameCount{-1};uintptr_t frames[24]{};
};
std::mutex threadTracesMutex;
std::map<uint32_t,std::shared_ptr<GuestThreadTrace>> threadTraces;
std::string mutexOwnerText(uint32_t handle);  // guest_threads.inc
thread_local std::shared_ptr<GuestThreadTrace> threadTrace;
// A stall report asks each guest thread for its host call chain (SIGURG): the
// handler walks the frame records from the interrupted context, which is
// async-signal-safe. Offsets are printed against the library base.
thread_local GuestThreadTrace* signalTrace=nullptr;
// Host threads that are not guest threads (DXVK's, the driver's) report into these.
struct HostFrames {std::atomic<pid_t> tid{0};std::atomic<int> frameCount{-1};uintptr_t frames[24]{};};
HostFrames hostFrames[48];std::atomic<unsigned> hostFrameSlots{0};
void recordNativeFrames(int,siginfo_t*,void* context){
    GuestThreadTrace* trace=signalTrace;
    HostFrames* other=nullptr;
    if(!trace){unsigned slot=hostFrameSlots.fetch_add(1);if(slot>=48)return;other=&hostFrames[slot];other->tid=gettid();}
    uintptr_t* framesOut=trace?trace->frames:other->frames;
    auto& countOut=trace?trace->frameCount:other->frameCount;
    const auto* uc=static_cast<const ucontext_t*>(context);
    int n=0;framesOut[n++]=uc->uc_mcontext.pc;framesOut[n++]=uc->uc_mcontext.regs[30];
    uintptr_t fp=uc->uc_mcontext.regs[29],sp=uc->uc_mcontext.sp;
    while(n<24&&fp>=sp&&fp-sp<(8u<<20)&&!(fp&15)){
        const uintptr_t* record=reinterpret_cast<const uintptr_t*>(fp);
        uintptr_t next=record[0],lr=record[1];if(!lr)break;
        framesOut[n++]=lr;if(next<=fp)break;fp=next;
    }
    countOut.store(n,std::memory_order_release);
}
std::string nativeFrameText(const uintptr_t* frames,int n);
std::string nativeFrameText(const GuestThreadTrace& trace){return nativeFrameText(trace.frames,trace.frameCount.load(std::memory_order_acquire));}
std::string nativeFrameText(const uintptr_t* frames,int n){
    std::string text;
    for(int i=0;i<n;++i){
        Dl_info info{};char item[96];
        if(dladdr(reinterpret_cast<void*>(frames[i]),&info)&&info.dli_fname){
            const char* file=std::strrchr(info.dli_fname,'/');file=file?file+1:info.dli_fname;
            std::snprintf(item,sizeof item," %s+%zx",file,size_t(frames[i]-uintptr_t(info.dli_fbase)));
        }else std::snprintf(item,sizeof item," %zx",size_t(frames[i]));
        text+=item;
    }
    return text;
}
void requestNativeFrames(){
    static std::once_flag installed;
    std::call_once(installed,[]{struct sigaction action{};action.sa_sigaction=recordNativeFrames;action.sa_flags=SA_SIGINFO|SA_RESTART;sigemptyset(&action.sa_mask);sigaction(SIGURG,&action,nullptr);});
    hostFrameSlots=0;for(auto& slot:hostFrames){slot.tid=0;slot.frameCount=-1;}
    std::set<pid_t> guest;for(auto& [id,trace]:threadTraces){trace->frameCount=-1;guest.insert(trace->tid);syscall(SYS_tgkill,getpid(),trace->tid,SIGURG);}
    if(DIR* tasks=opendir("/proc/self/task")){
        while(dirent* entry=readdir(tasks)){pid_t tid=atoi(entry->d_name);if(tid>0&&!guest.count(tid)&&tid!=gettid())syscall(SYS_tgkill,getpid(),tid,SIGURG);}
        closedir(tasks);
    }
}
// Non-guest host threads whose call chain passes through the game library.
void logHostThreadFrames(){
    unsigned count=std::min(hostFrameSlots.load(),48u);
    for(unsigned i=0;i<count;++i){
        int n=hostFrames[i].frameCount.load(std::memory_order_acquire);if(n<=0)continue;
        std::string text=nativeFrameText(hostFrames[i].frames,n);
        if(text.find("libblur_android")==std::string::npos&&text.find("vulkan")==std::string::npos&&text.find("gsl")==std::string::npos&&text.find("libc.so")==std::string::npos)continue;
        char name[32]="?";char path[64];std::snprintf(path,sizeof path,"/proc/self/task/%d/comm",int(hostFrames[i].tid.load()));
        if(FILE* f=std::fopen(path,"r")){if(std::fgets(name,sizeof name,f))name[strcspn(name,"\n")]=0;std::fclose(f);}
        NFS_RUNTIME_LOG(ANDROID_LOG_WARN,"BLUR","  host thread %d %s:%s",int(hostFrames[i].tid.load()),name,text.c_str());
    }
}
GuestThreadTrace& currentTrace(){
    if(!threadTrace){threadTrace=std::make_shared<GuestThreadTrace>();threadTrace->cpu=recomp_cpu;signalTrace=threadTrace.get();std::lock_guard<std::mutex> lock(threadTracesMutex);threadTraces[guestThreadId]=threadTrace;}
    return *threadTrace;
}
void forgetThreadTrace(){std::lock_guard<std::mutex> lock(threadTracesMutex);signalTrace=nullptr;threadTraces.erase(guestThreadId);threadTrace.reset();}
struct WaitScope {
    WaitScope(const char* what,uint32_t handle){auto& trace=currentTrace();trace.func=g_cur_func;trace.esp=g_esp;trace.handle=handle;trace.wait=what;}
    ~WaitScope(){currentTrace().wait=nullptr;}
};
std::atomic<int64_t> lastPresentMs{0};
int64_t steadyMs(){return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();}
void startStallWatch(){
    static std::once_flag started;
    std::call_once(started,[]{std::thread([]{
        int64_t reportedFor=0,forcedAt=0;
        // `adb shell touch .../files/dump_threads` asks for the same report every
        // 20 s while frames keep coming (a loading thread stuck behind a movie).
        static const char* const forceMarker="/storage/emulated/0/Android/data/com.androidevolved.blur/files/dump_threads";
        while(!stopRequested.load()){
            std::this_thread::sleep_for(std::chrono::seconds(2));
            int64_t last=lastPresentMs.load(),idle=steadyMs()-last;
            bool forced=access(forceMarker,F_OK)==0&&steadyMs()-forcedAt>=20000;
            if(!forced&&(guestPaused.load()||idle<12000||reportedFor==last))continue;
            if(forced)forcedAt=steadyMs();else reportedFor=last;
            NFS_RUNTIME_LOG(ANDROID_LOG_WARN,"BLUR","Guest %s: no frame for %lld s; guest threads:",forced?"thread report":"stall",static_cast<long long>(idle/1000));
            {
                // Where the running threads are over two seconds (400 samples).
                std::map<uint32_t,std::map<uint32_t,unsigned>> samples;
                for(int i=0;i<400;++i){
                    {std::lock_guard<std::mutex> lock(threadTracesMutex);
                     for(auto& [id,trace]:threadTraces)if(!trace->wait.load())++samples[id][__atomic_load_n(&trace->cpu->m_func,__ATOMIC_RELAXED)];}
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                }
                for(auto& [id,funcs]:samples){
                    std::vector<std::pair<unsigned,uint32_t>> top;for(auto& [f,n]:funcs)top.push_back({n,f});
                    std::sort(top.rbegin(),top.rend());std::string text;
                    for(size_t i=0;i<top.size()&&i<8;++i)text+=" "+hex(top[i].second)+"x"+std::to_string(top[i].first);
                    NFS_RUNTIME_LOG(ANDROID_LOG_WARN,"BLUR","  thread %u runs:%s",id,text.c_str());
                }
            }
            {std::lock_guard<std::mutex> lock(threadTracesMutex);requestNativeFrames();}
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            std::lock_guard<std::mutex> lock(threadTracesMutex);
            for(auto& [id,trace]:threadTraces){
                const char* wait=trace->wait.load();uint32_t handle=trace->handle.load();
                std::string detail,callers;
                // Read-only peeks at guest memory from this host thread: stable while the guest is stuck.
                if(wait&&!std::strcmp(wait,"EnterCriticalSection")&&memory&&memory->readable(handle,24))
                    detail=" (owner thread "+std::to_string(read32(handle+12))+", count "+std::to_string(read32(handle+8))+")";
                if(wait&&std::strstr(wait,"(mutex)"))detail=mutexOwnerText(handle);
                uint32_t esp=wait?trace->esp.load():__atomic_load_n(&trace->cpu->r_sp,__ATOMIC_RELAXED);
                for(unsigned i=0,found=0;memory&&i<256&&found<10;++i){
                    if(!memory->readable(esp+i*4,4))break;
                    uint32_t value=read32(esp+i*4);
                    if(value>=0x401000u&&value<0x88F2A5u&&recomp_lookup(value)==nullptr){callers+=" "+hex(value);++found;}
                }
                NFS_RUNTIME_LOG(ANDROID_LOG_WARN,"BLUR","  thread %u at %08x %s %08x%s; stack:%s",id,wait?trace->func.load():__atomic_load_n(&trace->cpu->m_func,__ATOMIC_RELAXED),
                    wait?wait:"running",wait?handle:0u,detail.c_str(),callers.c_str());
                NFS_RUNTIME_LOG(ANDROID_LOG_WARN,"BLUR","    host:%s",nativeFrameText(*trace).c_str());
            }
            logHostThreadFrames();
        }
    }).detach();});
}
void checkGuestThreadCancellation();
// Sleeps with the machine lock released (when this thread holds it).
void yieldGuestMachine(unsigned milliseconds=0,std::chrono::steady_clock::time_point deadline={}) {
    {MachineReleased released;
     if(deadline!=std::chrono::steady_clock::time_point{})std::this_thread::sleep_until(deadline);
     else if(milliseconds)std::this_thread::sleep_for(std::chrono::milliseconds(milliseconds));else std::this_thread::yield();}
    checkGuestThreadCancellation();
}
void pollGuestNetwork();
bool guestReceivesPending();
// Every native call and every 65536th lifted back edge passes here: one
// relaxed load unless something wants a thread's attention.
void attendGuest();
inline void checkGuestProgress(){if(__builtin_expect(attention.any(),0))attendGuest();}
__attribute__((noinline)) void attendGuest() {
    checkGuestThreadCancellation();
    while(guestPaused.load(std::memory_order_relaxed)&&!stopRequested.load())yieldGuestMachine(20);
    if(stopRequested.load(std::memory_order_relaxed))throw GuestStop("Guest execution cancelled");
    if(guestFaulted.load(std::memory_order_relaxed)){MachineHeld held;throw GuestStop(guestThreadFault);}
}
void checkGuestBackedge() {
    checkGuestProgress();
    if(std::chrono::steady_clock::now()>bootDeadline)throw GuestStop("CRT bring-up time budget reached at "+hex(g_cur_func));
    // 65536 back edges in Blur's recursive spinlock (0x00847000, lock cmpxchg8b
    // with no pause): its owner has probably lost its core.
    if(g_cur_func==0x00847000u)std::this_thread::yield();
}
constexpr uint32_t importBase = 0x7f000000u;
constexpr uint32_t stackBase = 0x20000000u, stackSize = 16u << 20, tib = 0x21000000u;

void* ptr(uint32_t va, uint64_t bytes) { return memory->address(va, bytes); }
uint32_t read32(uint32_t va) { uint32_t v; std::memcpy(&v, ptr(va,4),4); return v; }
void write32(uint32_t va, uint32_t v) { std::memcpy(ptr(va,4),&v,4); }
uint32_t arg(uint32_t index) { return read32(g_esp + 4 + index*4); }
void ret(uint32_t value, uint32_t argc) { g_eax=value; g_esp+=4+argc*4; }
std::string guestString(uint32_t address) {
    if(!address) return {};
    std::string s;
    for(uint32_t i=0;i<32768;++i) {
        char c=*static_cast<char*>(ptr(address+i,1));
        if(!c) return s;
        s.push_back(c);
    }
    throw GuestStop("Unterminated guest string at "+hex(address));
}
std::string lower(std::string s) {
    std::transform(s.begin(),s.end(),s.begin(),[](unsigned char c){return char(std::tolower(c));}); return s;
}
uint32_t allocate(uint32_t bytes) {
    uint32_t result=heaps->alloc(GuestHeaps::process,8,bytes);
    if(!result) throw GuestStop("Guest allocator exhausted");
    return result;
}
// Guest static TLS (MSVC __declspec(thread)): code reads the TLS array at
// fs:[2Ch] and indexes it with the image's _tls_index. Every guest TIB gets
// its own block (a copy of the .tls template plus zero fill) at that index,
// read from Blur.exe's TLS directory. Blur has no TLS callbacks; an image with
// some is refused rather than run without them.
void guestTlsAttach(uint32_t tib){
    const uint32_t base=0x00400000u, nt=base+read32(base+0x3c);
    const uint32_t dir=read32(nt+0x78+9*8), dirSize=read32(nt+0x78+9*8+4);
    if(!dir||!dirSize)return;
    const uint32_t t=base+dir,start=read32(t),end=read32(t+4),indexVa=read32(t+8),callbacks=read32(t+12),zero=read32(t+16);
    if(callbacks&&read32(callbacks))throw GuestStop("Guest image has TLS callbacks, which the runtime does not run");
    const uint32_t index=read32(indexVa),size=end-start;
    const uint32_t block=allocate(size+zero+16),array=allocate(4*(index+1));
    std::memcpy(ptr(block,size+zero),ptr(start,size),size);std::memset(ptr(block+size,zero+1),0,zero);
    for(uint32_t i=0;i<index;i++)write32(array+4*i,0);
    write32(array+4*index,block);write32(tib+0x2c,array);
}
void guestTlsDetach(uint32_t tib){
    const uint32_t array=read32(tib+0x2c);if(!array)return;
    const uint32_t base=0x00400000u, nt=base+read32(base+0x3c), dir=read32(nt+0x78+9*8);
    if(dir){const uint32_t block=read32(array+4*read32(read32(base+dir+8)));if(block)heaps->free(GuestHeaps::process,block);}
    heaps->free(GuestHeaps::process,array);write32(tib+0x2c,0);
}
void unsupported() {
    uint32_t index = (recomp_cpu->h_import-importBase)/16;
    throw GuestStop("HLE pendiente: " + imports.at(index).name + " desde " + hex(g_cur_func));
}
void getVersion() {
    uint32_t out = arg(0), bytes=read32(out);
    if (bytes != 148 && bytes != 156) { ret(0,1); return; }
    std::memset(ptr(out+4,bytes-4),0,bytes-4);
    write32(out+4,5); write32(out+8,1); write32(out+12,2600); write32(out+16,2);
    if (bytes==156) { auto* p=static_cast<unsigned char*>(ptr(out+148,8)); p[6]=1; }
    ret(1,1);
}
// guest_modules.inc (game DLLs run as lifted code) needs callGuest, so it comes later.
uint32_t loadGuestModule(const std::string& name);
bool freeGuestModule(uint32_t handle);
uint32_t guestModuleHandle(const std::string& name);
bool guestModuleExport(uint32_t handle,const std::string& name,uint32_t& va);
bool isGuestModule(uint32_t handle);
void moduleHandle() {
    if(!arg(0)) { ret(imageBase,1); return; }
    auto name=lower(guestString(arg(0)));
    auto separator=name.find_last_of("/\\"); if(separator!=std::string::npos) name=name.substr(separator+1);
    if(name=="speed2.exe") { ret(imageBase,1); return; }
    if(name.find('.')==std::string::npos) name+=".dll";
    if(uint32_t loaded=guestModuleHandle(name)) { ret(loaded,1); return; }
    auto module=modules.find(name);
    // Asked every frame for d3d9.dll and d3d9d.dll: one line per name, not one per call.
    static std::set<std::string> loggedLookups;
    if(loggedLookups.insert(name).second)
        NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","Module lookup %s",name.c_str());
    if(module==modules.end()) lastError=126;
    ret(module==modules.end()?0:module->second,1);
}
void heapCreate() {
    ret(heaps->create(arg(0),arg(1),arg(2)),3);
}
void heapAlloc() { ret(heaps->alloc(arg(0),arg(1),arg(2)),3); }
void heapFree() { ret(heaps->free(arg(0),arg(2)),3); }
void heapRealloc() { ret(heaps->realloc(arg(0),arg(1),arg(2),arg(3)),4); }
void heapSize() { ret(heaps->size(arg(0),arg(2)),3); }
void heapDestroy() { ret(heaps->destroy(arg(0)),1); }
void getProcessHeap() { ret(GuestHeaps::process,0); }
void getProcAddress();
#if defined(__ANDROID__) || defined(NFS_D3D9_BACKEND)
// D3D9 has its own lock: the loader threads create textures while the render
// thread draws, and neither holds up the other native calls. It is taken before
// the machine lock, never after.
std::mutex d3dMutex;
void direct3DCreate(){ret(createGuestD3D9(arg(0)),1);}
void freeD3DGuest(uint32_t address){heaps->free(GuestHeaps::process,address);}
void serviceGuestSound();
void reportImportCalls(unsigned frames);   // with the flag import_stats
extern std::atomic<uint64_t> jobWaitNanos,jobWaits;   // guest_kernel.inc
void d3dDispatch(){
    uint32_t token=recomp_cpu->h_import;
    // The arguments are read in place on the guest stack (one bounds check)
    // instead of copying 128 bytes for each D3D9 call.
    const uint32_t* args=static_cast<const uint32_t*>(ptr(g_esp+4,128));uint32_t count=0;
    if(d3d9StateUnchanged(recomp_cpu,token,args,&count)){ret(0,count);return;}
    std::unique_lock<std::mutex> d3d(d3dMutex);
    static uint64_t bridgeCalls=0;static std::chrono::nanoseconds bridgeTime{},presentTime{};
    // Time one call in 64 (and every Present) so the statistic does not cost
    // two clock reads on each of the ~40k calls in a race frame.
    bool timed=(++bridgeCalls&63u)==0||token==0x7e002110u;
    std::chrono::steady_clock::time_point bridgeStart;if(timed)bridgeStart=std::chrono::steady_clock::now();uint32_t result;
    try{result=dispatchGuestD3D9(recomp_cpu,token,args,&count);}catch(...){
        NFS_RUNTIME_LOG(ANDROID_LOG_ERROR,"BLUR","D3D9 guest caller=%08x stack=%08x token=%08x self=%08x",g_cur_func,g_esp,token,args[0]);throw;}
    // Sampled time per method token, for the slowest-methods line of the report.
    static std::unordered_map<uint32_t,std::pair<uint64_t,uint32_t>> methodTime;
    if(timed){auto spent=std::chrono::steady_clock::now()-bridgeStart;bridgeTime+=token==0x7e002110u?spent:spent*64;presentTime+=token==0x7e002110u?spent:std::chrono::nanoseconds{};
        auto& entry=methodTime[token];entry.first+=uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(spent).count())*(token==0x7e002110u?1:64);++entry.second;}
    if(token==0x7e002110u){nfs_widescreen_apply_frame_rate();lastPresentMs=steadyMs();startStallWatch();}
    if(token==0x7e002110u&&result==0){
        static FramePacer pacer;
        auto now=std::chrono::steady_clock::now();
        // Work since the frame began, without the pacer's wait, for the system's frame hints.
        static FrameWorkHint frameHint;static std::chrono::steady_clock::time_point frameBegan=now;
        {unsigned limit=frameLimit.load(std::memory_order_relaxed);
         frameHint.reportFrame(std::chrono::duration_cast<std::chrono::nanoseconds>(now-frameBegan).count(),1000000000ll/(limit?limit:60));}
        auto deadline=pacer.deadline(now,frameLimit.load(std::memory_order_relaxed));
        // Late frames incur no extra delay.
        if(deadline>now){d3d.unlock();yieldGuestMachine(0,deadline);d3d.lock();}
        frameBegan=std::chrono::steady_clock::now();
        static unsigned frames=0;static auto since=std::chrono::steady_clock::now();
        if(++frames==120){{MachineHeld held;serviceGuestSound();}auto now=std::chrono::steady_clock::now();double seconds=std::chrono::duration<double>(now-since).count();
            NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","Guest D3D9 presentation %.1f FPS over %.2f seconds; bridge ~%.2f ms/frame (present %.2f), %.0f calls/frame, %.0f more set nothing new",
                frames/seconds,seconds,double(bridgeTime.count())/1e6/frames,double(presentTime.count())/1e6/frames,double(bridgeCalls)/frames,double(d3d9TakeSkippedCalls())/frames);
            std::vector<std::pair<uint64_t,uint32_t>> slowest;for(auto& [method,entry]:methodTime)slowest.push_back({entry.first,method});
            std::sort(slowest.rbegin(),slowest.rend());std::string line;
            for(size_t i=0;i<slowest.size()&&i<6;++i){char item[64];std::snprintf(item,sizeof item," %08x:%.2fms",slowest[i].second,double(slowest[i].first)/1e6/frames);line+=item;}
            NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","Guest D3D9 slowest methods (token:ms/frame):%s",line.c_str());methodTime.clear();
            {long rss=0,swap=0;if(FILE* status=std::fopen("/proc/self/status","r")){char row[128];while(std::fgets(row,sizeof row,status)){std::sscanf(row,"VmRSS: %ld",&rss);std::sscanf(row,"VmSwap: %ld",&swap);}std::fclose(status);}
             unsigned long majorFaults=0;{static unsigned long previous=0;unsigned long total=0;if(FILE* stat=std::fopen("/proc/self/stat","r")){char text[1024];size_t n=std::fread(text,1,sizeof text-1,stat);text[n]=0;std::fclose(stat);
                 if(const char* end=std::strrchr(text,')'))std::sscanf(end+2,"%*c %*d %*d %*d %*d %*d %*u %*lu %*lu %lu",&total);}majorFaults=total-previous;previous=total;}
             NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","Memory: rss %ld MB, swap %ld MB; DXT copies %.1f MB (file %.0f MB); %lu major faults",rss/1024,swap/1024,
                 double(d3d9CompressedShadowBytes())/1048576.0,double(d3d9CompressedShadowFileBytes())/1048576.0,majorFaults);
             reportImportCalls(frames);
             NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","Job queue waits: %.2f ms/frame, %.0f a frame",double(jobWaitNanos.exchange(0))/1e6/frames,double(jobWaits.exchange(0))/frames);
             // Where it goes: the guest address space, GPU (kgsl) mappings, everything else. Only on
             // request: the kernel walks every page of the process for smaps, a hitch every 120 frames.
             static const bool detailed=guestTestFlag("memory_report");
             if(detailed){
             uint64_t guestLow=reinterpret_cast<uintptr_t>(memory->base()),guestHigh=guestLow+GuestMemory::size;long sums[4][2]={};int region=2;
             if(FILE* maps=std::fopen("/proc/self/smaps","r")){char row[512];while(std::fgets(row,sizeof row,maps)){unsigned long long low,high;long kb;
                 if(std::sscanf(row,"%llx-%llx",&low,&high)==2&&std::strchr(row,' ')){region=low>=guestLow&&high<=guestHigh?0:std::strstr(row,"kgsl")?1:std::strstr(row,"libblur_android.so")?3:2;continue;}
                 if(std::sscanf(row,"Rss: %ld",&kb)==1)sums[region][0]+=kb;else if(std::sscanf(row,"Swap: %ld",&kb)==1)sums[region][1]+=kb;}std::fclose(maps);}
             NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","Memory detail: guest %ld+%ld MB, kgsl %ld+%ld MB, game code %ld MB, other %ld+%ld MB (rss+swap)",
                 sums[0][0]/1024,sums[0][1]/1024,sums[1][0]/1024,sums[1][1]/1024,sums[3][0]/1024,sums[2][0]/1024,sums[2][1]/1024);}}
            frames=0;since=now;bridgeTime=presentTime=std::chrono::nanoseconds{};bridgeCalls=0;}
    }ret(result,count);}
#endif
// threadStart: a thread procedure may be stdcall or cdecl; Windows exits the thread right after either.
uint32_t callGuest(uint32_t va,const uint32_t* args,size_t count,uint32_t cleanup,bool threadStart);
// Braced argument lists stay on the host stack: callbacks run many times a
// frame and a std::vector per call cost a malloc/free pair.
inline uint32_t callGuest(uint32_t va,std::initializer_list<uint32_t> args,uint32_t cleanup=0,bool threadStart=false){return callGuest(va,args.begin(),args.size(),cleanup,threadStart);}
inline uint32_t callGuest(uint32_t va,const std::vector<uint32_t>& args,uint32_t cleanup=0,bool threadStart=false){return callGuest(va,args.data(),args.size(),cleanup,threadStart);}
// Entry points published to lifted code, which reads them without a lock.
std::array<std::atomic<recomp_func_t>,8192> importEntries{};
#include "guest_threads.inc"
#include "guest_files.inc"
#include "guest_kernel.inc"
#include "guest_kernel_blur.inc"
#include "guest_advapi_blur.inc"
#include "guest_user32_blur.inc"
#include "guest_input.inc"
#include "guest_audio.inc"
#include "guest_network.inc"
#include "guest_msvcrt.inc"
uint32_t terminationTestEvent=0,terminationTestWait=0,terminationTestTerminate=0;
std::set<uint32_t> terminationTestEntered;
void terminationTestEntry(){
    uint32_t mode=arg(0);terminationTestEntered.insert(mode);
    if(mode==2){callGuest(terminationTestTerminate,{0xfffffffeu,93});throw GuestStop("Self termination returned");}
    if(mode==0)callGuest(terminationTestWait,{terminationTestEvent,UINT32_MAX});
    for(;;){checkGuestProgress();yieldGuestMachine(1);}
}
void testGuestThreadTermination(){
    State saved;saved.save();uint32_t savedError=lastError;
    auto imported=[](const char* name){for(uint32_t i=0;i<imports.size();++i)if(imports[i].name==std::string("kernel32.dll!")+name)return importBase+i*16;return 0u;};
    uint32_t create=imported("CreateThread"),terminate=imported("TerminateThread"),wait=imported("WaitForSingleObject"),code=imported("GetExitCodeThread"),close=imported("CloseHandle");
    if(!create||!terminate||!wait||!code||!close)throw GuestStop("Thread termination test imports missing");
    uint32_t data=allocate(16),event=nextEventHandle++;
    eventHandles.emplace(event,std::make_shared<GuestEvent>(GuestEvent{true,false}));
    terminationTestEvent=event;terminationTestWait=wait;terminationTestTerminate=terminate;terminationTestEntered.clear();
    size_t importCount=imports.size();uint32_t start=importBase+uint32_t(importCount)*16;
    imports.push_back({"selfcheck!termination",terminationTestEntry});std::vector<uint32_t> handles;
    auto require=[](bool ok){if(!ok)throw GuestStop("Thread termination regression failed");};
    auto finished=[&](uint32_t handle,uint32_t expected){
        require(callGuest(wait,{handle,2000})==0);
        require(callGuest(code,{handle,data})==1&&read32(data)==expected);
    };
    try{
        require(callGuest(terminate,{0x12345678,1})==0&&lastError==6);
        for(uint32_t mode:{0u,1u,3u}){
            uint32_t handle=callGuest(create,{0,0,start,mode,mode==3?4u:0u,0});require(handle!=0);handles.push_back(handle);
            if(mode!=3){auto until=std::chrono::steady_clock::now()+std::chrono::seconds(2);
                while(!terminationTestEntered.count(mode)){require(std::chrono::steady_clock::now()<until);yieldGuestMachine(1);}}
            require(callGuest(wait,{handle,0})==258);
            require(callGuest(terminate,{handle,40+mode})==1);finished(handle,40+mode);
            require(callGuest(terminate,{handle,999})==1);finished(handle,40+mode);
            if(mode==3)require(!terminationTestEntered.count(mode));
        }
        uint32_t self=callGuest(create,{0,0,start,2,0,0});require(self!=0);handles.push_back(self);finished(self,93);
        for(uint32_t handle:handles)require(callGuest(close,{handle})==1);
        handles.clear();reapGuestThreads();imports.resize(importCount);importEntries[importCount]=nullptr;eventHandles.erase(event);
        heaps->free(GuestHeaps::process,data);saved.load();lastError=savedError;
        NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","Thread termination passed: blocked, running, suspended, self, completed, exit codes, waits and ABI");
    }catch(...){
        for(uint32_t handle:handles){auto t=threadHandles.find(handle);if(t!=threadHandles.end()){t->second->terminateRequested=true;t->second->terminateCode=1;}}
        throw;
    }
}
void testGuestScheduling(){
    State original;original.save();uint32_t savedError=lastError,savedTLS=tlsValues[1087];
    MachineReleased parallel;
    g_eax=0x11223344;g_fs_base=0x21000000;g_st[0]=123.5;g_xmm[7].u64[0]=0x123456789abcdef0ull;
    lastError=111;tlsValues[1087]=0x55;
    std::atomic<bool> done{false};std::string failure,workerFailure;
    std::thread worker([&]{
        std::unique_lock<MachineMutex> lease(machine,std::defer_lock);machineLease=&lease;GuestCpuScope cpu(9000);
        State fresh;fresh.eax=0xaabbccdd;fresh.fs=0xdead1000;fresh.st[0]=-456.25;fresh.xmm[7].u64[0]=0xfedcba9876543210ull;fresh.load();
        lastError=222;tlsValues[1087]=0xaa;
        try{for(unsigned i=0;i<100;++i){checkGuestProgress();yieldGuestMachine(i%10==0);
            if(g_eax!=0xaabbccdd||g_fs_base!=0xdead1000||g_st[0]!=-456.25||g_xmm[7].u64[0]!=0xfedcba9876543210ull||lastError!=222||tlsValues[1087]!=0xaa)
                throw GuestStop("Guest worker context was not isolated");}}
        catch(const std::exception& error){workerFailure=error.what();}
        forgetThreadTrace();done=true;machineLease=nullptr;
    });
    try{while(!done){checkGuestProgress();yieldGuestMachine(0,std::chrono::steady_clock::now()+std::chrono::milliseconds(1));
        if(g_eax!=0x11223344||g_fs_base!=0x21000000||g_st[0]!=123.5||g_xmm[7].u64[0]!=0x123456789abcdef0ull||lastError!=111||tlsValues[1087]!=0x55)
            failure="Main guest context was not preserved during handover";
    }}catch(const std::exception& error){failure=error.what();}
    worker.join();original.load();lastError=savedError;tlsValues[1087]=savedTLS;
    if(failure.empty())failure=workerFailure;
    if(!failure.empty())throw GuestStop(failure);
    NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","Guest scheduler passed 100 checks in parallel with separate integer, FS, x87, XMM, TLS and last-error state");
}
void testGuestSoundCaps(){
    State saved;saved.save();
    uint32_t output=allocate(96),device=createSoundObject(1);
    write32(output,96);
    uint32_t result=callGuest(soundMethodBase+0x1000+4*16,{device,output});
    bool ok=result==0&&read32(output)==96&&read32(output+4)==0xf1f&&read32(output+8)==100&&
        read32(output+12)==200000&&read32(output+16)==1&&read32(output+20)==0;
    callGuest(soundMethodBase+0x1000+2*16,{device});heaps->free(GuestHeaps::process,output);saved.load();
    if(!ok)throw GuestStop("DirectSound PCM capabilities regression");
    NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","DirectSound caps passed: mono/stereo, 8/16-bit, continuous rates, software buffers and guest ABI");
}
void d3dperfSetOptions(){ret(0,1);}
recomp_func_t resolveFunction(const std::string& dll, const std::string& name) {
    if((dll=="shfolder.dll"||dll=="shell32.dll")&&name=="SHGetFolderPathA")return shellFolderPath;
    if(dll=="dsound.dll"&&(name=="#1"||name=="DirectSoundCreate"))return directSoundCreate;
    if(dll=="dsound.dll"&&(name=="#11"||name=="DirectSoundCreate8"))return directSoundCreate;   // same object; it answers IID_IDirectSound8
    if(dll=="dsound.dll"&&(name=="#2"||name=="DirectSoundEnumerateA"))return directSoundEnumerateA;
    if(dll=="dinput8.dll"&&name=="DirectInput8Create")return directInputCreate;
    if(dll=="xinput1_3.dll"&&(name=="#2"||name=="XInputGetState"))return xinputGetState;
    if(dll=="xinput1_3.dll"&&(name=="#3"||name=="XInputSetState"))return xinputSetState;
    if(dll=="gdi32.dll"&&name=="DeleteObject")return deleteGdiObject;
#if defined(__ANDROID__) || defined(NFS_D3D9_BACKEND)
    if(dll=="d3d9.dll"&&name=="Direct3DCreate9")return direct3DCreate;
    // void D3DPERF_SetOptions(DWORD): only tells PIX not to profile; no PIX here.
    if(dll=="d3d9.dll"&&name=="D3DPERF_SetOptions")return d3dperfSetOptions;
#endif
    if(dll=="advapi32.dll"&&name=="RegOpenKeyA")return regOpenKeyA;
    if(dll=="advapi32.dll"&&name=="RegOpenKeyExA")return regOpenKeyExA;
    if(dll=="advapi32.dll"&&name=="RegCloseKey")return regCloseKey;
    if(dll=="advapi32.dll"&&name=="RegCreateKeyA")return regOpenKeyA;  // same 3 arguments; the game key exists
    if(dll=="advapi32.dll"&&name=="RegQueryValueExA")return regQueryValueExA;
    if(dll=="advapi32.dll"&&name=="RegSetValueExA")return regSetValueExA;
    if(dll=="advapi32.dll"){auto found=blurAdvapiFunctions.find(name);if(found!=blurAdvapiFunctions.end())return found->second;}
    if(dll=="ws2_32.dll"||dll=="wsock32.dll"){auto found=networkFunctions.find(name);if(found!=networkFunctions.end())return found->second;}
    if(dll=="msvcrt.dll"){auto found=msvcrtFunctions.find(name);if(found!=msvcrtFunctions.end())return found->second;}
    if(dll=="netapi32.dll"&&name=="Netbios")return netbios;
    if(dll=="iphlpapi.dll"&&name=="GetAdaptersInfo")return getAdaptersInfo;
    if(dll=="tapi32.dll"&&name=="lineInitialize")return lineInitialize;
    if(dll=="tapi32.dll"&&name=="lineShutdown")return lineShutdown;
    if(dll=="user32.dll") {auto found=windowFunctions.find(name);if(found!=windowFunctions.end())return found->second;
        auto extra=windowModuleFunctions.find(name);if(extra!=windowModuleFunctions.end())return extra->second;
        auto blur=blurUser32Functions.find(name);if(blur!=blurUser32Functions.end())return blur->second;}
    if(dll=="winmm.dll") {auto found=timerFunctions.find(name);if(found!=timerFunctions.end())return found->second;}
    if (dll == "kernel32.dll") {
        auto resource=resourceFunctions.find(name);if(resource!=resourceFunctions.end())return resource->second;
        auto file=fileFunctions.find(name);if(file!=fileFunctions.end())return file->second;
        auto kernel=kernelFunctions.find(name); if(kernel!=kernelFunctions.end()) return kernel->second;
        auto moduleOnly=kernelModuleFunctions.find(name); if(moduleOnly!=kernelModuleFunctions.end()) return moduleOnly->second;
        if (name=="GetVersionExA") return getVersion;
        if (name=="GetModuleHandleA") return moduleHandle;
        if (name=="HeapCreate") return heapCreate;
        if (name=="HeapAlloc") return heapAlloc;
        if (name=="HeapFree") return heapFree;
        if (name=="HeapReAlloc") return heapRealloc;
        if (name=="HeapSize") return heapSize;
        if (name=="HeapDestroy") return heapDestroy;
        if (name=="GetProcessHeap") return getProcessHeap;
        auto blur=blurKernelFunctions.find(name); if(blur!=blurKernelFunctions.end()) return blur->second;
    }
    return unsupported;
}
void getProcAddress() {
    uint32_t module=arg(0),namePointer=arg(1);
    auto found=std::find_if(modules.begin(),modules.end(),[&](auto& m){return m.second==module;});
    auto name=namePointer<=0xffff?"#"+std::to_string(namePointer):guestString(namePointer);
    if(uint32_t va;found==modules.end()&&guestModuleExport(module,name,va)) { ret(va,2); return; }
    if(found==modules.end()) { lastError=isGuestModule(module)?127:126; ret(0,2); return; }
    auto full=found->first+"!"+name;
    for(uint32_t i=0;i<imports.size();++i) if(imports[i].name==full) { ret(importBase+i*16,2); return; }
    // Only advertise exports that are actually implemented, not permissive stubs.
    auto fn=resolveFunction(found->first,name);
    if(fn==unsupported) { lastError=127; ret(0,2); return; }
    uint32_t va=importBase+uint32_t(imports.size())*16;
    imports.push_back({full,fn}); ret(va,2);
}

template<class T> T fileStruct(const std::vector<unsigned char>& file, uint64_t offset) {
    if (offset > file.size() || sizeof(T) > file.size()-offset) throw GuestStop("Truncated PE structure");
    T value{}; std::memcpy(&value,file.data()+offset,sizeof value); return value;
}
void moduleRange(uint32_t size, uint32_t rva, uint64_t bytes) {
    if (rva > size || bytes > uint64_t(size)-rva) throw GuestStop("PE image range invalid");
}
std::string moduleString(uint32_t base, uint32_t size, uint32_t rva) {
    moduleRange(size,rva,1); std::string value;
    for (uint32_t i=rva; i<size && value.size()<512; ++i) {
        char c = *static_cast<char*>(ptr(base+i,1)); if (!c) return value; value.push_back(c);
    }
    throw GuestStop("Unterminated PE import name");
}
void imageRange(uint32_t rva, uint64_t bytes) { moduleRange(imageSize,rva,bytes); }
extern "C" float blur_widescreen_menu_fov(float aspect);   // runtime/common/blur_widescreen.c
extern "C" nfs_override_fn blur_widescreen_lookup(uint32_t va);
extern "C" void blur_securom_vm_init(uint32_t process_id);
extern "C" void blur_guest_longjmp(void);   // runtime/common/blur_setjmp.c
extern "C" void blur_fatal(const char* why,uint32_t a,uint32_t b){
    char line[256];std::snprintf(line,sizeof line,"%s (0x%08x, 0x%08x)",why,a,b);throw GuestStop(line);
}
struct DeferredModuleImport{std::string dll,name;uint32_t slot;};
std::vector<DeferredModuleImport> deferredModuleImports;
bool isLiftedModuleName(const std::string& dll);
uint32_t loadGuestModule(const std::string& name);
bool guestModuleExport(uint32_t handle,const std::string& name,uint32_t& va);
// Writes an import token into every IAT slot of a mapped image (Speed.exe or a game DLL).
void bindImports(uint32_t base, uint32_t size, uint32_t directoryRva, uint32_t directorySize) {
    moduleRange(size,directoryRva,directorySize);
    bool terminated=false;
    for (uint32_t offset=0; uint64_t(offset)+sizeof(pe_import_descriptor)<=directorySize; offset+=sizeof(pe_import_descriptor)) {
        pe_import_descriptor descriptor{};
        std::memcpy(&descriptor,ptr(base+directoryRva+offset,sizeof descriptor),sizeof descriptor);
        if (!descriptor.Name && !descriptor.FirstThunk) { terminated=true; break; }
        auto dll=moduleString(base,size,descriptor.Name);
        std::transform(dll.begin(),dll.end(),dll.begin(),[](unsigned char c){return char(std::tolower(c));});
        // d3dx9_42.dll imports the system msvcrt.dll; Blur runs the real VC90
        // CRT as a lifted module, whose exports are a superset. One CRT also
        // means one heap and one errno/locale state for the game and D3DX.
        if(dll=="msvcrt.dll"&&isLiftedModuleName("msvcr90.dll"))dll="msvcr90.dll";
        if(isLiftedModuleName(dll)){
            // A DLL that runs as lifted code (d3dx9_26.dll): its slots get the
            // export VAs once it is mapped and its DllMain ran (bindDeferredModuleImports).
            uint32_t names=descriptor.OriginalFirstThunk ? descriptor.OriginalFirstThunk : descriptor.FirstThunk;
            for(uint32_t i=0;;++i){
                uint32_t nameRva=names+i*4,iatRva=descriptor.FirstThunk+i*4;
                moduleRange(size,nameRva,4);moduleRange(size,iatRva,4);
                uint32_t thunk=read32(base+nameRva);if(!thunk)break;
                std::string name=(thunk&PE_ORDINAL_FLAG)?"#"+std::to_string(thunk&0xffff):moduleString(base,size,thunk+2);
                if(dll=="msvcr90.dll"&&name=="longjmp"){
                    // Guest setjmp is lifted in place (scripts/blur_lifter.py); its
                    // longjmp must restore that record, not run the CRT's own.
                    uint32_t va=importBase+uint32_t(imports.size())*16;
                    imports.push_back({"msvcr90.dll!longjmp (guest setjmp records)",blur_guest_longjmp});
                    write32(base+iatRva,va);continue;
                }
                deferredModuleImports.push_back({dll,name,base+iatRva});write32(base+iatRva,0);
            }
            continue;
        }
        if(!modules.count(dll)) modules[dll]=0x71000000u+uint32_t(modules.size())*0x10000u;
        uint32_t names=descriptor.OriginalFirstThunk ? descriptor.OriginalFirstThunk : descriptor.FirstThunk;
        for (uint32_t i=0;;++i) {
            uint64_t nameRva=uint64_t(names)+i*4ull, iatRva=uint64_t(descriptor.FirstThunk)+i*4ull;
            if (nameRva>UINT32_MAX || iatRva>UINT32_MAX) throw GuestStop("PE thunk overflow");
            moduleRange(size,uint32_t(nameRva),4); moduleRange(size,uint32_t(iatRva),4);
            uint32_t thunk=read32(base+uint32_t(nameRva)); if (!thunk) break;
            std::string name;
            if (thunk&PE_ORDINAL_FLAG) name="#"+std::to_string(thunk&0xffff);
            else { moduleRange(size,thunk,3); name=moduleString(base,size,thunk+2); }
            if (imports.size()>=4096) throw GuestStop("Too many PE imports");
            if(dll=="msvcrt.dll")if(uint32_t cell=msvcrtData(name)){write32(base+uint32_t(iatRva),cell);continue;}  // data export
            uint32_t va=importBase+uint32_t(imports.size())*16;
            recomp_func_t fn=resolveFunction(dll,name);
            // Every import without an HLE body, once, at bind time: the full
            // list in one run instead of one stop per first call.
            if(fn==unsupported)NFS_RUNTIME_LOG(ANDROID_LOG_WARN,"BLUR","HLE missing at bind: %s!%s",dll.c_str(),name.c_str());
            imports.push_back({dll+"!"+name,fn});
            write32(base+uint32_t(iatRva),va);
        }
    }
    if (!terminated) throw GuestStop("Unterminated PE import descriptors");
}
void loadImage(const char* path) {
    std::ifstream stream(path,std::ios::binary);
    if (!stream) throw GuestStop("Cannot open game PE");
    std::vector<unsigned char> file((std::istreambuf_iterator<char>(stream)),{});
    auto dos=fileStruct<pe_dos_header>(file,0);
    if (dos.e_magic!=0x5a4d || dos.e_lfanew<0) throw GuestStop("Invalid DOS header");
    auto nt=fileStruct<pe_nt_headers32>(file,dos.e_lfanew);
    if (nt.Signature!=0x4550 || nt.FileHeader.Machine!=0x14c || nt.OptionalHeader.Magic!=0x10b ||
        nt.FileHeader.SizeOfOptionalHeader<sizeof(pe_opt_header32)) throw GuestStop("Expected x86 PE32");
    auto opt=nt.OptionalHeader; imageBase=opt.ImageBase; imageSize=opt.SizeOfImage;
    resourceRva=opt.DataDirectory[2].VirtualAddress;resourceSize=opt.DataDirectory[2].Size;
    if (imageBase!=0x400000 || imageSize!=0x1cce000 || opt.AddressOfEntryPoint!=0x1bc9000)  // Blur.exe (SHA-256 6832d823...4594)
        throw GuestStop("PE layout does not match generated Blur code");
    // The loader maps whole pages: speed.exe's SizeOfImage (0x678E4E) is not
    // page aligned and its last section's raw data runs to 0x679000.
    imageSize=(imageSize+0xfffu)&~0xfffu;
    memory->commit(imageBase,imageSize);
    imageRange(0,opt.SizeOfHeaders);
    if (opt.SizeOfHeaders>file.size()) throw GuestStop("Truncated PE headers");
    std::memcpy(ptr(imageBase,opt.SizeOfHeaders),file.data(),opt.SizeOfHeaders);
    uint64_t sections=uint64_t(dos.e_lfanew)+24+nt.FileHeader.SizeOfOptionalHeader;
    for (uint32_t i=0;i<nt.FileHeader.NumberOfSections;++i) {
        auto sec=fileStruct<pe_section_header>(file,sections+i*sizeof(pe_section_header));
        imageRange(sec.VirtualAddress,std::max(sec.VirtualSize,sec.SizeOfRawData));
        if (uint64_t(sec.PointerToRawData)+sec.SizeOfRawData>file.size()) throw GuestStop("Truncated PE section");
        std::memcpy(ptr(imageBase+sec.VirtualAddress,sec.SizeOfRawData),file.data()+sec.PointerToRawData,sec.SizeOfRawData);
    }
    // The header entry is the image's SecuROM-unwrap loader; the port runs the
    // MSVC9 mainCRTStartup (OEP) and does the loader's work itself
    // (blur_securom_vm_init, runtime/common/blur_securom_vm.c).
    entry=0x00d44515u;
    // Guest VAs stay fixed; the 64-bit host base is ADDR's offset. No PE
    // relocation toward the host address and no executable x86 mapping.
    auto directory=opt.DataDirectory[PE_DIR_IMPORT];
    bindImports(imageBase,imageSize,directory.VirtualAddress,directory.Size);
    NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","Guest PE mapped: base=%08x size=%08x entry=%08x; %zu imports bound; %u lifted functions",
        imageBase,imageSize,entry,imports.size(),recomp_dispatch_count);
}
uint32_t callGuest(uint32_t va, const uint32_t* args, size_t count, uint32_t cleanup, bool threadStart) {
    State saved; saved.save();
    MachineReleased parallel;   // lifted code never runs under the lock
    try {
        recomp_func_t fn=recomp_lookup_manual(va);if(!fn)fn=recomp_lookup(va);
        if (!fn) fn=recomp_lookup_import(va);
        if (!fn) throw GuestStop("No guest function at " + hex(va));
        for (size_t i=count;i--;) { g_esp-=4; write32(g_esp,args[i]); }
        g_esp-=4; write32(g_esp,RECOMP_RETADDR);
        fn(); g_esp+=cleanup;
        if (g_esp!=saved.esp&&!(threadStart&&g_esp+4u*uint32_t(count)==saved.esp)) throw GuestStop("Guest call stack imbalance at " + hex(va));
        uint32_t result=g_eax; saved.load(); return result;
    } catch (...) { saved.load(); throw; }
}
#include "guest_modules.inc"
void timerTestCallback(){timerTestCalls.push_back(arg(0));ret(0,5);}
void testGuestTimers(){
    auto imported=[&](const std::string& name){for(uint32_t i=0;i<imports.size();++i)if(imports[i].name==name)return importBase+i*16;return 0u;};
    uint32_t set=imported("winmm.dll!timeSetEvent"),kill=imported("winmm.dll!timeKillEvent");
    if(!set||!kill){NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","Guest timer self-check skipped: the game imports no timeSetEvent/timeKillEvent");return;}
    auto wait=[&](unsigned count){auto until=std::chrono::steady_clock::now()+std::chrono::seconds(2);while(timerTestCalls.size()<count){if(std::chrono::steady_clock::now()>until)throw GuestStop("Timer callback deadline failed");checkGuestProgress();yieldGuestMachine(1);}};
    timerTestActive=true;timerTestCalls.clear();
    try{
        auto first=callGuest(set,{2,0,timerTestAddress,0,0x100});if(!first)throw GuestStop("Timer creation failed");wait(1);
        if(timerTestCalls[0]!=first||timerHandles.count(first))throw GuestStop("One-shot timer retirement failed");
        auto worker=timerWorker->id;
        auto periodic=callGuest(set,{2,0,timerTestAddress,0,0x101});wait(3);
        if(callGuest(kill,{periodic})||timerHandles.count(periodic))throw GuestStop("Periodic timer cancellation failed");
        size_t after=timerTestCalls.size();auto cancelled=callGuest(set,{20,0,timerTestAddress,0,0x100});
        if(callGuest(kill,{cancelled}))throw GuestStop("Pending timer cancellation failed");
        auto until=std::chrono::steady_clock::now()+std::chrono::milliseconds(25);while(std::chrono::steady_clock::now()<until){checkGuestProgress();yieldGuestMachine(1);}
        if(timerTestCalls.size()!=after||!timerHandles.empty()||timerWorker->id!=worker||guestThreads.size()!=1)throw GuestStop("Timer cancellation/worker reuse failed");
        timerTestActive=false;
        NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","Timer worker passed: one-shot, periodic, synchronous cancel, pending cancel, retirement and single-thread reuse");
    }catch(...){timerTestActive=false;for(auto& timer:timerHandles)timer.second->cancelled=true;timerHandles.clear();throw;}
}
void testGuestFileTime(){
    auto imported=[&](const std::string& name){for(uint32_t i=0;i<imports.size();++i)if(imports[i].name==name)return importBase+i*16;return 0u;};
    uint32_t local=imported("kernel32.dll!FileTimeToLocalFileTime"),system=imported("kernel32.dll!FileTimeToSystemTime");
    if(!local||!system){  // the self-check drives the game's own imports; Speed.exe has neither
        NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","Guest FILETIME self-check skipped: the game imports no FILETIME conversion");
        return;
    }
    uint32_t data=allocate(48);uint64_t epoch=116444736000000000ull+1234ull*10000ull;
    std::memset(ptr(data,48),0xa5,48);std::memcpy(ptr(data,8),&epoch,8);
    bool okay=callGuest(local,{data,data+8})==1&&read32(data+8)==uint32_t(epoch)&&read32(data+12)==uint32_t(epoch>>32)
        &&callGuest(system,{data+8,data+16})==1;
    const uint16_t expected[]={1970,1,4,1,0,0,1,234};
    okay=okay&&!std::memcmp(ptr(data+16,16),expected,16)&&read32(data+32)==0xa5a5a5a5u;
    okay=okay&&callGuest(local,{data,data})==0;
    uint64_t invalid=0x8000000000000000ull;std::memcpy(ptr(data,8),&invalid,8);
    okay=okay&&callGuest(system,{data,data+16})==0;
    heaps->free(GuestHeaps::process,data);
    if(!okay)throw GuestStop("Guest file-time conversion self-check failed");
    NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","Guest UTC FILETIME conversions passed: epoch, milliseconds, guards and invalid input");
}
void testGuestCriticalSections(){
    auto imported=[&](const std::string& name){for(uint32_t i=0;i<imports.size();++i)if(imports[i].name=="kernel32.dll!"+name)return importBase+i*16;return 0u;};
    uint32_t initialize=imported("InitializeCriticalSection"),enter=imported("EnterCriticalSection"),leave=imported("LeaveCriticalSection"),remove=imported("DeleteCriticalSection"),increment=imported("InterlockedIncrement");
    if(!initialize||!enter||!leave||!remove||!increment){NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","Guest critical-section self-check skipped: imports missing");return;}
    uint32_t data=allocate(48);std::memset(ptr(data,48),0xa5,48);
    callGuest(initialize,{data});callGuest(enter,{data});callGuest(enter,{data});
    bool okay=read32(data+8)==2&&read32(data+12)==guestThreadId&&read32(data+24)==0xa5a5a5a5u;
    callGuest(leave,{data});okay=okay&&read32(data+8)==1&&read32(data+12)==guestThreadId;
    callGuest(leave,{data});okay=okay&&read32(data+8)==0&&read32(data+12)==0&&read32(data+4)==UINT32_MAX;
    // Two host threads in parallel: a plain counter under the critical section
    // and an interlocked one must both come out exact.
    write32(data+32,0);write32(data+36,0);constexpr uint32_t rounds=20000;
    const uint32_t stack=allocate(4096);std::string failure;
    auto work=[&]{for(uint32_t i=0;i<rounds;++i){callGuest(enter,{data});write32(data+32,read32(data+32)+1);callGuest(leave,{data});callGuest(increment,{data+36});}};
    auto began=std::chrono::steady_clock::now();
    {MachineReleased parallel;
     std::thread other([&]{std::unique_lock<MachineMutex> lease(machine,std::defer_lock);machineLease=&lease;GuestCpuScope cpu(9002);g_esp=stack+4032;g_fs_base=tib;
         try{work();}catch(const std::exception& error){failure=error.what();}forgetThreadTrace();machineLease=nullptr;});
     try{work();}catch(...){other.join();throw;}other.join();}
    double ns=std::chrono::duration<double,std::nano>(std::chrono::steady_clock::now()-began).count()/(rounds*3);
    if(!failure.empty())throw GuestStop("Guest critical-section worker: "+failure);
    okay=okay&&read32(data+32)==2*rounds&&read32(data+36)==2*rounds&&read32(data+8)==0;
    callGuest(remove,{data});
    heaps->free(GuestHeaps::process,stack);heaps->free(GuestHeaps::process,data);
    if(!okay)throw GuestStop("Guest critical-section self-check failed");
    NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","Guest critical sections passed recursion, owner, guards and 2x%u contended rounds in parallel (%.0f ns per native call)",rounds,ns);
}
} // namespace

#ifdef NFS_SERVER_DLL
extern "C" const recomp_dispatch_entry_t server_recomp_dispatch_table[];
extern "C" const uint32_t server_recomp_dispatch_count;
#endif
// Lifted guest modules (recomp/gen_{d3dx,bink,crt,d3dc}, run_lift.py --prefix): see guest_modules.inc.
extern "C" const recomp_dispatch_entry_t d3dx_recomp_dispatch_table[],bink_recomp_dispatch_table[],crt_recomp_dispatch_table[],d3dc_recomp_dispatch_table[];
extern "C" const uint32_t d3dx_recomp_dispatch_count,bink_recomp_dispatch_count,crt_recomp_dispatch_count,d3dc_recomp_dispatch_count;
namespace {
// Every indirect call and virtual method resolves its target here, so use an
// open-addressing table (built once, read-only afterwards) instead of a binary
// search over ~28k entries with a cache miss per step.
struct DispatchHash {
    static constexpr uint32_t slots=1u<<19;
    std::unique_ptr<uint32_t[]> keys{new uint32_t[slots]()};
    std::unique_ptr<recomp_func_t[]> funcs{new recomp_func_t[slots]()};
    static uint32_t slot(uint32_t va){return (va*0x9e3779b1u)>>13;}
    void add(const recomp_dispatch_entry_t* table,uint32_t count){
        for(uint32_t i=0;i<count;++i){
            uint32_t va=table[i].address,s=slot(va);
            if(va-0x7c000000u<0x04000000u)throw GuestStop("Lifted function overlaps reserved native dispatch stubs");
            while(keys[s])s=(s+1)&(slots-1);
            keys[s]=va;funcs[s]=table[i].func;
        }
    }
    DispatchHash(){
        add(recomp_dispatch_table,recomp_dispatch_count);
        add(d3dx_recomp_dispatch_table,d3dx_recomp_dispatch_count);
        add(bink_recomp_dispatch_table,bink_recomp_dispatch_count);
        add(crt_recomp_dispatch_table,crt_recomp_dispatch_count);
        add(d3dc_recomp_dispatch_table,d3dc_recomp_dispatch_count);
#ifdef NFS_SERVER_DLL
        add(server_recomp_dispatch_table,server_recomp_dispatch_count);
#endif
        uint32_t used=0;for(uint32_t i=0;i<slots;++i)used+=keys[i]!=0;
        if(used>slots/2)throw GuestStop("Dispatch hash over half full: "+std::to_string(used));
    }
    recomp_func_t find(uint32_t va)const{
        if(!va)return nullptr;
        for(uint32_t s=slot(va);keys[s];s=(s+1)&(slots-1))if(keys[s]==va)return funcs[s];
        return nullptr;
    }
};
const DispatchHash& dispatchHash(){static const DispatchHash hash;return hash;}
}
extern "C" recomp_func_t recomp_lookup(uint32_t va) {
    // Sound/input/D3D COM and import stubs resolve in recomp_lookup_import.
    // Avoid an always-failing hash probe on every native method call. The
    // table constructor checks that no lifted module occupies this range.
    if(va-0x7c000000u<0x04000000u)return nullptr;
    return dispatchHash().find(va);
}
extern "C" int nfs_guest_readable(uint32_t va,uint32_t n){return memory&&memory->readable(va,n);}
// Blur's Lua binding NetServices.NetworkConnectionActive (0x00C17180, a C
// closure the Lua VM calls indirectly): lua_pushboolean(L, adapterMonitor.connected)
// with the monitor's byte at 0x011B3749, then return 1. Profile/Boot.lua asks it
// once after "press start" (Boot_TryConnection, and again through
// net_CanReconnectToDemonware) and on PC opens the online-account screen
// (Account/NetLogin.lua) when it is true. Blur's online services (Demonware) are
// shut down, so unless the player asks for that screen the start-up check
// answers false and the game boots straight into the menus. Every later call
// gets the real adapter state: the LAN and online screens ask it again and,
// with false, refused LAN play ("No hay ninguna conexion de red").
std::atomic<bool> showOnlineLogin{false};
void networkConnectionActiveBinding(){
    uint32_t state=arg(0);uint8_t connected=*static_cast<const uint8_t*>(ptr(0x011B3749u,1));
    // The boot check: the first call and its repeat within the same moment.
    static std::chrono::steady_clock::time_point bootCheck{};
    static bool bootSeen=false;
    auto now=std::chrono::steady_clock::now();
    if(!bootSeen){bootSeen=true;bootCheck=now;}
    bool boot=now-bootCheck<std::chrono::seconds(2);
    bool reported=connected&&(showOnlineLogin.load()||!boot);
    static int calls=0;
    if(++calls<=20)NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","NetServices.NetworkConnectionActive #%d: adapter %s, reported %s%s",
        calls,connected?"connected":"down",reported?"true":"false",boot&&!showOnlineLogin.load()?" (start-up check: online login skipped)":"");
    callGuest(0x00AE2D90u,{state,reported?1u:0u},8);   // lua_pushboolean (cdecl: the caller pops 8 bytes)
    ret(1,0);
}
void setGuestOnlineLogin(bool show){showOnlineLogin=show;}
int guestGraphicalDetail=0;
void setGuestGraphicalDetail(int detail){guestGraphicalDetail=detail>=1&&detail<=4?detail:0;}
// The game reads its graphical detail (1-4) from %APPDATA%\Bizarre Creations\Blur\settings.xml
// and uses 2 while the file does not exist; its options menu rewrites the file.
// Keep every other setting the file holds, or write the game's own defaults.
void applyGuestGraphicalDetail(){
    if(!guestGraphicalDetail)return;
    std::filesystem::path path;
    try{path=gamePath("C:\\blur\\AppData\\Roaming\\Bizarre Creations\\Blur\\settings.xml");}catch(...){return;}
    std::string text;
    if(FILE* in=std::fopen(path.c_str(),"rb")){char buffer[4096];size_t n=std::fread(buffer,1,sizeof buffer,in);std::fclose(in);text.assign(buffer,n);}
    const std::string key="graphical_detail=\"";auto at=text.find(key);
    if(at!=std::string::npos){
        auto end=text.find('"',at+key.size());if(end==std::string::npos)return;
        if(text.compare(at+key.size(),end-at-key.size(),std::to_string(guestGraphicalDetail))==0)return;
        text.replace(at+key.size(),end-at-key.size(),std::to_string(guestGraphicalDetail));
    }else{
        char buffer[400];std::snprintf(buffer,sizeof buffer,"<application_settings version=\"1\"/>\r\n<shared_graphical_settings width=\"%u\" height=\"%u\" x=\"0\" y=\"0\" multisample=\"0\" windowed=\"0\" vsync=\"0\" graphical_detail=\"%d\"/>\r\n",
            renderWidth.load()?renderWidth.load():1280u,renderHeight.load()?renderHeight.load():720u,guestGraphicalDetail);
        text=buffer;
    }
    std::error_code error;std::filesystem::create_directories(path.parent_path(),error);
    if(FILE* out=std::fopen(path.c_str(),"wb")){std::fwrite(text.data(),1,text.size(),out);std::fclose(out);
        NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","Graphical detail %d written to the game's settings",guestGraphicalDetail);}
}
// Indirect calls repeat a few hundred targets: a direct-mapped cache answers them
// before the override checks and the hash probe. Each entry packs the guest VA
// with the function's offset from an anchor in this library, so a reader sees a
// whole pair or a mismatch, without a lock. Only fixed answers are cached (the
// overrides below and lifted functions), not the SecuROM VM's run-time stubs.
std::atomic<uint64_t> indirectCache[8192];
inline uint32_t indirectSlot(uint32_t va){return ((va>>2)^(va>>15))&8191u;}
recomp_func_t lookupManualUncached(uint32_t va,bool& cacheable);
recomp_func_t lookupManualSlow(uint32_t va);
extern "C" recomp_func_t recomp_lookup_manual(uint32_t va) {
    const uintptr_t anchor=reinterpret_cast<uintptr_t>(&recomp_lookup_manual);
    // Imports (D3D9 methods, Win32 shims: ~15k calls a race frame) are never
    // lifted or overridden: straight to their entry, which also records the
    // token d3dDispatch reads. They used to miss here and in the lifted hash first.
    if(va-0x7c000000u<0x04000000u){
#if defined(__ANDROID__) || defined(NFS_D3D9_BACKEND)
        if(va-0x7e001000u<0xf000u){checkGuestProgress();recomp_cpu->h_import=va;return d3dDispatch;}
#endif
        return recomp_lookup_import(va);
    }
    uint64_t entry=indirectCache[indirectSlot(va)].load(std::memory_order_relaxed);
    if(__builtin_expect(uint32_t(entry>>32)==va&&va,1))return reinterpret_cast<recomp_func_t>(anchor+uintptr_t(intptr_t(int32_t(uint32_t(entry)))));
    return lookupManualSlow(va);
}
// Apart, so that the answers above need no stack frame.
__attribute__((noinline)) recomp_func_t lookupManualSlow(uint32_t va) {
    const uintptr_t anchor=reinterpret_cast<uintptr_t>(&recomp_lookup_manual);
    bool cacheable=false;recomp_func_t fn=lookupManualUncached(va,cacheable);
    if(fn&&cacheable){
        intptr_t offset=intptr_t(reinterpret_cast<uintptr_t>(fn))-intptr_t(anchor);
        if(offset==intptr_t(int32_t(offset)))indirectCache[indirectSlot(va)].store((uint64_t(va)<<32)|uint32_t(int32_t(offset)),std::memory_order_relaxed);
    }
    return fn;
}
recomp_func_t lookupManualUncached(uint32_t va,bool& cacheable) {
    cacheable=!(crtSortTestActive||timerTestActive);
    if(va==0x00C17180u)return networkConnectionActiveBinding;
    if(nfs_override_fn fn=blur_widescreen_lookup(va))return fn;
    if(va-0x7c000000u<0x04000000u)return nullptr;   // native entries: recomp_lookup_import
    if(crtSortTestActive&&va==crtSortTestAddress)return crtQsort;
    if(crtSortTestActive&&va==crtCompareTestAddress)return crtCompareTest;
    if(timerTestActive&&va==timerTestAddress)return timerTestCallback;
    // Every indirect call asks here first. A lifted function answers from the
    // hash at once: the SecuROM VM lookup behind nfs_override_lookup reads ten
    // guest context slots per call (~3% of the machine in a race) and only
    // ever matches its cpuid stubs in heap/data, which are never lifted (and
    // a lifted copy of one would run the same cpuid; and; ret).
    if(recomp_func_t lifted=recomp_lookup(va))return lifted;
    cacheable=false;
    return nfs_override_lookup(va);
}
#ifdef __ANDROID__
// symbol_order.txt links the functions a race runs (~12 MB of the ~520 MB of
// lifted code) between these two markers. On a 4 GB phone the page cache kept
// only part of them and refaulted the rest from the APK thousands of times a
// second, which froze races; mlock keeps them resident. Apps may lock 64 MB.
extern "C" __attribute__((used,noinline)) void blur_hot_text_begin(){__asm__ volatile("");}
extern "C" __attribute__((used,noinline)) void blur_hot_text_end(){__asm__ volatile("");}
void pinHotCode(){
    const uintptr_t page=uintptr_t(sysconf(_SC_PAGESIZE));
    uintptr_t begin=reinterpret_cast<uintptr_t>(&blur_hot_text_begin),end=reinterpret_cast<uintptr_t>(&blur_hot_text_end);
    if(end<=begin||end-begin>(48u<<20)){NFS_RUNTIME_LOG(ANDROID_LOG_WARN,"BLUR","Hot code not grouped (%p..%p): not locked",reinterpret_cast<void*>(begin),reinterpret_cast<void*>(end));return;}
    // Functions met for the first time in a race sit right after the profiled ones.
    begin&=~(page-1);end=(end+(4u<<20)+page-1)&~(page-1);
    auto started=std::chrono::steady_clock::now();
    int result=mlock(reinterpret_cast<void*>(begin),end-begin);
    NFS_RUNTIME_LOG(result?ANDROID_LOG_WARN:ANDROID_LOG_INFO,"BLUR","Hot code locked in memory: %.1f MB %s (%lld ms)",double(end-begin)/1048576.0,result?strerror(errno):"ok",
        static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now()-started).count()));
}
#endif
namespace {
// What lifted code calls for an import: the HLE body under the machine lock.
void enterNative(){
    MachineHeld held;const uint32_t index=(recomp_cpu->h_import-importBase)/16;
    auto& import=imports[index];
    if(++import.calls<=3)
        NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","Guest import %s from %08x",import.name.c_str(),g_cur_func);
    import.function();
}
void enterSound(){MachineHeld held;soundToken=recomp_cpu->h_import;soundDispatch();}
void enterInput(){MachineHeld held;inputToken=recomp_cpu->h_import;inputDispatch();}
// Frequent calls that need none of the HLE's tables, or lock what they need.
// longjmp must not hold the lock: it never returns here to release it.
const std::set<recomp_func_t>& parallelImports(){
    static const std::set<recomp_func_t> set={enterCritical,tryEnterCritical,leaveCritical,initializeCritical,initializeCriticalSpin,deleteCritical,
        interlockedExchange,interlockedIncrement,interlockedDecrement,interlockedCompareExchange,interlockedExchangeAdd,
        tlsGet,tlsSet,getLastError,setLastError,threadId,currentProcess,currentThread,processId,isDebugger,
        tickCount,performanceCounter,performanceFrequency,systemFileTime,switchToThread,sleepShim,sleepEx,
        heapAlloc,heapFree,heapRealloc,heapSize,getProcessHeap,encodePointer,raiseException,blur_guest_longjmp};
    return set;
}
void publishImport(uint32_t index){
    if(index>=importEntries.size())throw GuestStop("Too many imports");
    recomp_func_t function=imports[index].function;
    importEntries[index].store(parallelImports().count(function)?function:enterNative,std::memory_order_release);
}
}
// DXVK (android/dxvk/0004) after a failed submission or fence: the GPU lost the
// device (an Adreno 610 does this now and then in a race). Nothing draws again
// in this process, so the guest stops and the launcher reports it, rather than
// a picture frozen for good.
extern "C" void dxvkAndroidDeviceLost(int status){
    static std::once_flag reported;
    std::call_once(reported,[status]{
        NFS_RUNTIME_LOG(ANDROID_LOG_ERROR,"BLUR","Vulkan device lost (VkResult %d): stopping the game",status);
        setGuestThreadFault("La GPU del telefono perdio el dispositivo grafico (VK_ERROR_DEVICE_LOST)");
    });
}
__attribute__((noinline)) recomp_func_t lookupImportSlow(uint32_t va);
namespace {
// Calls of each import between two reports, for the diagnostic flag import_stats.
std::atomic<bool> countImports{false};std::atomic<uint32_t> importCalls[8192];
void reportImportCalls(unsigned frames){
    static const bool wanted=countImports=guestTestFlag("import_stats");if(!wanted)return;
    std::vector<std::pair<uint32_t,uint32_t>> top;for(uint32_t i=0;i<8192;++i)if(uint32_t n=importCalls[i].exchange(0))top.push_back({n,i});
    std::sort(top.rbegin(),top.rend());std::string line;
    for(size_t i=0;i<top.size()&&i<16;++i)line+=" "+(top[i].second<imports.size()?imports[top[i].second].name:"?")+"="+std::to_string(top[i].first/frames);
    NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","Imports per frame:%s",line.c_str());
}
}
extern "C" recomp_func_t recomp_lookup_import(uint32_t va) {
    if(__builtin_expect(!attention.any()&&va>=importBase&&!(va%16)&&!countImports.load(std::memory_order_relaxed),1)){
        const uint32_t index=(va-importBase)/16;
        if(index<importEntries.size())if(recomp_func_t entry=importEntries[index].load(std::memory_order_acquire)){recomp_cpu->h_import=va;return entry;}
    }
    return lookupImportSlow(va);
}
recomp_func_t lookupImportSlow(uint32_t va) {
    checkGuestProgress();
    recomp_cpu->h_import=va;
    if(va%16)return nullptr;
    if(va>=importBase&&countImports.load(std::memory_order_relaxed))importCalls[((va-importBase)/16)&8191].fetch_add(1,std::memory_order_relaxed);
    if(va>=importBase){
        uint32_t index=(va-importBase)/16;
        if(index>=importEntries.size())return nullptr;
        recomp_func_t entry=importEntries[index].load(std::memory_order_acquire);
        if(!entry&&index<imports.size()){MachineHeld held;publishImport(index);entry=importEntries[index].load();}
        return entry;
    }
#if defined(__ANDROID__) || defined(NFS_D3D9_BACKEND)
    if(va>=0x7e001000u&&va<0x7e010000u)return d3dDispatch;
#endif
    if(va>=soundMethodBase+0x1000&&va<soundMethodBase+0x3000)return enterSound;
    if(va>=inputMethodBase+0x1000&&va<inputMethodBase+0x5000)return enterInput;  // kinds 1-4: DirectInput, keyboard, mouse, gamepad
    return nullptr;
}
extern "C" void recomp_unresolved(const char* kind,uint32_t va,uint32_t from) {
    NFS_RUNTIME_LOG(ANDROID_LOG_ERROR,"BLUR","Unresolved %s %08x from %08x: eax=%08x ebx=%08x ecx=%08x edx=%08x esi=%08x edi=%08x esp=%08x",
        kind,va,from,g_eax,g_ebx,g_ecx,g_edx,g_esi,g_edi,g_esp);
    if(from==0x00826749u&&memory->readable(g_edi,24))
        NFS_RUNTIME_LOG(ANDROID_LOG_ERROR,"BLUR","Callback descriptor: %08x %08x %08x %08x %08x %08x",
            read32(g_edi),read32(g_edi+4),read32(g_edi+8),read32(g_edi+12),read32(g_edi+16),read32(g_edi+20));
    throw GuestStop(std::string(kind)+" unresolved "+hex(va)+" from "+hex(from));
}
extern "C" void recomp_unimpl(uint32_t va,const char* what) {
    throw GuestStop("Instruction unsupported at "+hex(va)+": "+what);
}
extern "C" void recomp_dump_trace(const char*) {}
// Builds with RECOMP_CHECK_CLEAN (arm64_guest.h): a register store that
// tools/lift/clean_regs.py leaves out would have changed the register file.
extern "C" void recomp_clean_broken(uint32_t from,int reg) {
    static std::atomic<unsigned> seen{0};
    if(seen++<40)NFS_RUNTIME_LOG(ANDROID_LOG_ERROR,"BLUR","Register %d not clean at a call or return of %08x",reg,from);
}
// (NFSU2 rewrites its six-resolution menu here and intercepts the selector; Speed.exe's
// resolution menu is not mapped yet, so the game keeps its own modes and DXVK scales.)

std::string connectGuestRuntime(const char* executable) {
    stayOnPerformanceCores(true);prctl(PR_SET_NAME,"blur-main");  // the guest main thread
    std::unique_lock<MachineMutex> guard(machine);machineLease=&guard;
    if (memory) return "Runtime guest ya inicializado";
    GuestCpuScope cpu(1);currentTrace();imports.reserve(8192);
    State original; original.save();
    try {
        stopRequested=false;
        // Interactive Android sessions stop through lifecycle cancellation.
#ifdef __ANDROID__
        bootDeadline=std::chrono::steady_clock::time_point::max();
#else
        bootDeadline=std::chrono::steady_clock::now()+std::chrono::minutes(5);
#endif
        recomp_yield_hook=checkGuestBackedge;
        memory=std::make_unique<GuestMemory>(uintptr_t(RECOMP_MEM_BASE));
        hostGameRoot=std::string(executable); hostGameRoot=hostGameRoot.substr(0,hostGameRoot.find_last_of('/'));
        g_mem_base=reinterpret_cast<ptrdiff_t>(memory->base());
        NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","Guest memory base %p (host address = base + guest VA)",memory->base());
#ifdef __ANDROID__
        pinHotCode();
#endif
        testGuestHeaps(*memory);
        NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","Guest heaps passed ownership, realloc preservation, zero tail, in-place failure and reuse checks");
        heaps=std::make_unique<GuestHeaps>(*memory);
        applyGuestGraphicalDetail();
#if defined(__ANDROID__) || defined(NFS_D3D9_BACKEND)
        configureD3D9Bridge(memory->base(),allocate,freeD3DGuest);
#endif
        loadImage(executable);
        nfs_frontend_cursor_units(1);  // touch hands out the cursor in front-end units
        if(guestWidescreen){
            nfs_widescreen_init(hostGameRoot.c_str());
            // Landscape surface: the long side over the short one.
            float longSide=float(std::max(displayWidth.load(),displayHeight.load())),shortSide=float(std::min(displayWidth.load(),displayHeight.load()));
            float aspect=shortSide>0?longSide/shortSide:16.f/9.f;
            nfs_widescreen_set_display_aspect(aspect);
            // The 3D menu layer's field of view (blur_widescreen.c): wider than 16:9, its top bar was cut off.
            {const float fov=blur_widescreen_menu_fov(aspect);uint32_t bits;std::memcpy(&bits,&fov,4);
             if(read32(0x00E8C2A0u)!=0x3f833333u)throw GuestStop("menu field of view constant not found");
             write32(0x00E8C2A0u,bits);}
            // Clickable menu items look for the cursor at x*858-109, a 16:9 screen in the menus' 480-line
            // units. Wider, a tap missed the item under the finger, more the farther from the centre.
            if(aspect>16.f/9.f*1.01f){
                if(read32(0x00EA7A54u)!=0x44568000u||read32(0x00EA7A50u)!=0x42da0000u)throw GuestStop("menu cursor constants not found");
                const float span=480.f*aspect,margin=span*.5f-320.f;uint32_t bits;
                std::memcpy(&bits,&span,4);write32(0x00EA7A54u,bits);std::memcpy(&bits,&margin,4);write32(0x00EA7A50u,bits);}
            NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","Wide display aspect %.3f; proportional HUD and original camera retained",aspect);
        }else NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","Widescreen disabled: original 4:3 geometry");
        memory->commit(stackBase,stackSize); memory->commit(tib,0x1000);
        State fresh; fresh.esp=stackBase+stackSize-64; fresh.fs=tib; fresh.load();
        write32(tib,0xffffffff); write32(tib+4,stackBase+stackSize); write32(tib+8,stackBase); write32(tib+0x18,tib); guestTlsAttach(tib);
        testGuestScheduling();
        testGuestInput();
        testGuestSoundCaps();
        testGuestTimers();
        testGuestFileTime();
        testGuestCriticalSections();
        testGuestQsort();
        testGuestNetwork();
        testGuestThreadTermination();
        // Restore a clean CPU state before executing the real CRT entry.
        fresh.load();
        bindDeferredModuleImports();
        fresh.load();
        blur_securom_vm_init(static_cast<uint32_t>(getpid()));  // same value as the HLE GetCurrentProcessId
        fresh.load();
        NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","Entering actual lifted CRT entry %08x",entry);
        uint32_t result=callGuest(entry,{});
        joinGuestThreads(guard);machineLease=nullptr;shutdownGuestSound();
#if defined(__ANDROID__) || defined(NFS_D3D9_BACKEND)
        shutdownD3D9Bridge();
#endif
        original.load();
        return "Entrada guest terminada: "+std::to_string(result);
    } catch (const std::exception& e) {
        if(!guard.owns_lock())guard.lock();
        NFS_RUNTIME_LOG(ANDROID_LOG_WARN,"BLUR","Guest integration boundary: %s",e.what());
        joinGuestThreads(guard);machineLease=nullptr;shutdownGuestSound();
#if defined(__ANDROID__) || defined(NFS_D3D9_BACKEND)
        shutdownD3D9Bridge();
#endif
        original.load();
        return std::string("Arranque guest detenido: ")+e.what();
    }
}
void requestGuestRuntimeStop() {stopRequested=true;}
void setGuestPaused(bool paused) {
    // The AAudio stream keeps pulling from looping voices while the guest is
    // paused: in the background the last mixed sound repeated until the app
    // closed. Pause the output with the guest and restart it on resume.
    bool previous=guestPaused.exchange(paused);
    if(previous!=paused&&soundStream){
        aaudio_result_t status=paused?AAudioStream_requestPause(soundStream):AAudioStream_requestStart(soundStream);
        if(status!=AAUDIO_OK)NFS_RUNTIME_LOG(ANDROID_LOG_WARN,"NFS","Audio %s failed: %d",paused?"pause":"resume",int(status));
    }
}
bool guestDrivingControls() {return inputDrivingMode.load();}
std::mutex guestNoticeMutex;std::string guestNotice;
void postGuestNotice(const std::string& text){std::lock_guard<std::mutex> lock(guestNoticeMutex);guestNotice=text;}
std::string takeGuestNotice(){std::lock_guard<std::mutex> lock(guestNoticeMutex);std::string text;text.swap(guestNotice);return text;}
void setGuestPad(unsigned user,const float axes[6],float leftTrigger,float rightTrigger,uint32_t buttons,int hatX,int hatY){
    if(user>3)return;
    std::lock_guard<std::mutex> lock(inputMutex);
    InputPad& pad=inputPads[user];
    for(unsigned i=0;i<6;++i)pad.axis[i]=std::max(-1.f,std::min(1.f,axes[i]));
    pad.trigger[0]=std::max(0.f,std::min(1.f,leftTrigger));pad.trigger[1]=std::max(0.f,std::min(1.f,rightTrigger));
    pad.buttons=buttons;pad.hatX=hatX;pad.hatY=hatY;
}
void setGuestPadUsers(uint32_t mask){
    std::lock_guard<std::mutex> lock(inputMutex);
    mask=(mask|1u)&15u;
    if(mask!=xinputPadMask)NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","XInput users connected: mask %x",unsigned(mask));
    for(unsigned user=1;user<4;++user)if(!(mask>>user&1))inputPads[user]=InputPad{};
    xinputPadMask=mask;
}
void setGuestPadConnected(bool connected){
    std::lock_guard<std::mutex> lock(inputMutex);
    if(connected!=inputPadConnected)NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","Gamepad %s",connected?"connected":"disconnected");
    inputPadConnected=connected;if(!connected)inputPad=InputPad{};
}
bool guestGamepadInUse(){return inputPadAcquired.load()>0;}
void setGuestDisplaySize(unsigned width,unsigned height){displayWidth=width;displayHeight=height;}
bool guestTestFlag(const char* name);
void setGuestResolution(unsigned width,unsigned height){
    std::lock_guard<MachineMutex> lock(machine);if(memory)return;
    // Test switches: is a scene limited by the GPU? Same picture, fewer pixels.
    for(unsigned lines:{270u,360u,540u})if(guestTestFlag(("res_"+std::to_string(lines)).c_str())&&height){width=(width*lines/height)&~1u;height=lines;break;}
    if(width<320||height<240||width>8192||height>8192){renderWidth=renderHeight=0;return;}
    renderWidth=width;renderHeight=height;
    nfs_widescreen_set_resolution(width,height);
#if defined(__ANDROID__) || defined(NFS_D3D9_BACKEND)
    setD3D9RenderSize(width,height);
#endif
    NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","Selected render resolution %ux%u",width,height);
}
void setGuestFrameLimit(unsigned framesPerSecond){
    frameLimit=(framesPerSecond>=30&&framesPerSecond<=240)?framesPerSecond:0;
    // The game paces itself to 1/60 s; let it run at the cap (uncapped: the 120 Hz display).
    nfs_widescreen_set_frame_rate(frameLimit.load()?frameLimit.load():120);
    NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","Android frame limit %u FPS (0 means uncapped)",frameLimit.load());
}
void setGuestKey(unsigned scan,bool down){if(scan>=256)return;std::lock_guard<std::mutex> lock(inputMutex);if(bool(inputKeys[scan])==down)return;
    {static unsigned logged=0;if(++logged<=64)NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","Key scan=%02x %s",scan,down?"down":"up");}inputKeys[scan]=down?0x80:0;recordInputKey(scan,down);enqueueGuestKey(scan,down);}
void clearGuestInput(){std::lock_guard<std::mutex> lock(inputMutex);for(unsigned scan=0;scan<256;++scan)if(inputKeys[scan]){recordInputKey(scan,false);enqueueGuestKey(scan,false);}inputKeys.fill(0);inputMouseButtons.fill(0);inputMouseX=inputMouseY=inputMouseZ=0;touchButtons.clear();touchMoved=false;}
void setGuestPointer(float x,float y,int phase){
    guestPointerX=std::clamp(x,0.f,1.f);guestPointerY=std::clamp(y,0.f,1.f);
    {std::lock_guard<std::mutex> lock(inputMutex);touchMoved=true;if(phase!=1)touchButtons.push_back(phase==0?0x80:0);}
    enqueueGuestPointer(phase);
}
void typeGuestText(const std::vector<uint32_t>& characters){enqueueGuestText(characters);}
void setGuestOnlineServer(const std::string& host){std::lock_guard<MachineMutex> lock(machine);if(!memory&&!host.empty())onlineServer=host;}
void setGuestLanNetwork(uint64_t handle){
    if(lanNetwork.exchange(handle)!=handle)NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","LAN network: %s",handle?"Wi-Fi":"none");
}
void setGuestNetworkIdentity(uint64_t identity){
    std::lock_guard<MachineMutex> lock(machine);if(memory)return;
    for(unsigned i=0;i<6;++i)guestNetworkMac[i]=uint8_t(identity>>(8*i));
    guestNetworkMac[0]=(guestNetworkMac[0]&0xfcu)|2u; // locally administered, unicast
}
void setGuestWidescreen(bool enabled){std::lock_guard<MachineMutex> lock(machine);if(!memory)guestWidescreen=enabled;}
void setGuestLanguage(const char* language){
    std::lock_guard<MachineMutex> lock(machine);if(memory)return;
    for(const char* known:{"English","Spanish","French","German","Italian"})
        if(language&&std::strcmp(known,language)==0){guestLanguage=known;NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","Selected guest language: %s",known);return;}
    guestLanguage="English";
}
