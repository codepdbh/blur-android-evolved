// CPU placement for the guest. Guest threads run one at a time under the machine
// lock, so each one looks lightly loaded to the kernel scheduler even when together
// they fill a core. MediaTek's scheduler then leaves them on the little cores:
// a Dimensity 8300 reported 14 FPS at 360p, where the GPU cannot be the limit, while
// Snapdragons with less CPU kept 60. Guest threads stay on the big cores, and the
// frame thread tells the system its frame times (ADPF, Android 12+).
#pragma once
#include "runtime_log.h"
#include <dlfcn.h>
#include <sched.h>
#include <unistd.h>
#include <cstdint>
#include <cstdio>
#include <string>

inline long readCpuValue(unsigned cpu,const char* file){
    char path[96];std::snprintf(path,sizeof path,"/sys/devices/system/cpu/cpu%u/%s",cpu,file);
    long value=-1;
    if(FILE* input=std::fopen(path,"r")){if(std::fscanf(input,"%ld",&value)!=1)value=-1;std::fclose(input);}
    return value;
}
// Cores with at least 60% of the fastest one; empty when that is all of them or
// the kernel does not say (nothing to choose, so the affinity is left alone).
// Fast cores: at least 60% of the fastest one's capacity. With four or more, every
// guest thread stays on them. With fewer (2+6 designs: Helio G85/G99, capacities
// 516x6 and 1024x2), only the game's main thread does: all guest threads on two
// cores ran slower than Android's placement (U1/U2 reports), while leaving the main
// thread free made Most Wanted lag again on a Helio G99 (MW #892).
enum class CorePolicy {none,mainThread,allThreads};
inline const cpu_set_t& performanceCores(CorePolicy* policy=nullptr){
    static CorePolicy chosenPolicy=CorePolicy::none;
    static const cpu_set_t set=[]{
        constexpr unsigned maximum=32;long speed[maximum];unsigned online=0;long fastest=0;
        const char* file="cpu_capacity";
        if(readCpuValue(0,file)<=0)file="cpufreq/cpuinfo_max_freq";
        std::string report;
        for(unsigned cpu=0;cpu<maximum;++cpu){
            speed[cpu]=readCpuValue(cpu,file);
            if(speed[cpu]<=0)continue;
            ++online;fastest=std::max(fastest,speed[cpu]);
            report+=(report.empty()?"":" ")+std::to_string(speed[cpu]);
        }
        cpu_set_t chosen;CPU_ZERO(&chosen);unsigned count=0;
        for(unsigned cpu=0;cpu<maximum;++cpu)if(speed[cpu]>0&&speed[cpu]*10>=fastest*6){CPU_SET(cpu,&chosen);++count;}
        chosenPolicy=count==0||count>=online?CorePolicy::none:count>=4?CorePolicy::allThreads:CorePolicy::mainThread;
        NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","CPU cores (%s): %s; %u fast; %s",file,report.c_str(),count,
            chosenPolicy==CorePolicy::allThreads?"guest threads on the fast cores":
            chosenPolicy==CorePolicy::mainThread?"main guest thread on the fast cores":"no affinity");
        return chosen;
    }();
    if(policy)*policy=chosenPolicy;
    return set;
}
inline void stayOnPerformanceCores(bool mainThread=false){
    CorePolicy policy=CorePolicy::none;const cpu_set_t& set=performanceCores(&policy);
    bool pin=policy==CorePolicy::allThreads||(policy==CorePolicy::mainThread&&mainThread);
    if(pin&&sched_setaffinity(0,sizeof set,&set))
        NFS_RUNTIME_LOG(ANDROID_LOG_WARN,"BLUR","Guest thread affinity refused: errno %d",errno);
}

// Guest threads run in parallel: only the game's main thread keeps the fast cores
// (and the display priority Android gives the activity's threads). The others
// (the game's job workers, its audio DSP, loaders) inherited both from the thread
// that created them, so seven busy threads queued on four cores and the main
// thread waited its turn: 63% of a core in a race at 9 FPS on a Redmi Note 8.
// They now go wherever the scheduler puts them, at the priority the game asked.
#include <sys/resource.h>
#include <sys/prctl.h>
inline int guestNice(int32_t priority){
    switch(priority){case 15:return -8;case 2:return -6;case 1:return -3;case 0:return 0;case -1:return 2;case -2:return 4;default:return 8;}
}
inline void setGuestNice(pid_t tid,int32_t priority){setpriority(PRIO_PROCESS,tid,guestNice(priority));}
inline void workerPlacement(uint32_t id,int32_t priority){
    cpu_set_t all;CPU_ZERO(&all);
    for(unsigned cpu=0;cpu<CPU_SETSIZE&&cpu<64;++cpu)if(readCpuValue(cpu,"cpu_capacity")>0||readCpuValue(cpu,"cpufreq/cpuinfo_max_freq")>0)CPU_SET(cpu,&all);
    if(CPU_COUNT(&all))sched_setaffinity(0,sizeof all,&all);
    setGuestNice(gettid(),priority);
    char name[16];std::snprintf(name,sizeof name,"blur-guest-%u",id);prctl(PR_SET_NAME,name);
}
// Threads of this process with the given name (/proc/self/task/*/comm).
#include <dirent.h>
#include <cstring>
#include <vector>
inline std::vector<pid_t> threadsNamed(const char* name){
    std::vector<pid_t> found;
    if(DIR* tasks=opendir("/proc/self/task")){
        while(dirent* entry=readdir(tasks)){
            if(entry->d_name[0]<'0'||entry->d_name[0]>'9')continue;
            char path[64],comm[32]={};std::snprintf(path,sizeof path,"/proc/self/task/%s/comm",entry->d_name);
            if(FILE* input=std::fopen(path,"r")){if(std::fgets(comm,sizeof comm,input)){comm[std::strcspn(comm,"\n")]=0;if(!std::strcmp(comm,name))found.push_back(pid_t(std::atoi(entry->d_name)));}std::fclose(input);}
        }
        closedir(tasks);
    }
    return found;
}
// APerformanceHint is API 33 in the NDK headers' sense; this APK starts at API 29.
class FrameWorkHint {
    using Manager=struct APerformanceHintManager;
    using Session=struct APerformanceHintSession;
    int (*report_)(Session*,int64_t)=nullptr;
    Session* session_=nullptr;
    bool tried_=false;
public:
    void reportFrame(int64_t workNanoseconds,int64_t targetNanoseconds){
        if(!tried_){
            tried_=true;
            void* library=dlopen("libandroid.so",RTLD_NOW|RTLD_LOCAL);
            auto getManager=library?reinterpret_cast<Manager*(*)()>(dlsym(library,"APerformanceHint_getManager")):nullptr;
            auto create=library?reinterpret_cast<Session*(*)(Manager*,const int32_t*,size_t,int64_t)>(dlsym(library,"APerformanceHint_createSession")):nullptr;
            report_=library?reinterpret_cast<int(*)(Session*,int64_t)>(dlsym(library,"APerformanceHint_reportActualWorkDuration")):nullptr;
            // DXVK's CS thread records every frame's Vulkan commands: after the
            // game's main thread, the frame's critical path. It joins the fast
            // cores and the frame hints (named by android/dxvk/0006).
            std::vector<int32_t> threads{int32_t(gettid())};
            CorePolicy policy=CorePolicy::none;const cpu_set_t& fast=performanceCores(&policy);
            for(pid_t thread:threadsNamed("dxvk-cs")){
                threads.push_back(thread);
                if(policy!=CorePolicy::none)sched_setaffinity(thread,sizeof fast,&fast);
            }
            Manager* manager=getManager?getManager():nullptr;
            if(manager&&create&&report_)session_=create(manager,threads.data(),threads.size(),targetNanoseconds);
            NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","ADPF frame hints: %s (%zu threads)",session_?"on":"not available",threads.size());
        }
        if(session_&&workNanoseconds>0)report_(session_,workNanoseconds);
    }
};
