// Diagnostics behind the test flag "driver_syscalls": what the Vulkan driver
// asks the kernel for on DXVK's CS thread. Without root there is no kernel
// profile, and simpleperf shows only user time; here the calls the driver's
// libraries make are timed from inside the process, through their own import
// tables. Off by default, nothing is patched then.
namespace driverCalls{
struct Stat{uint64_t count=0,nanos=0,bytes=0,faults=0;};
std::mutex guard;std::map<std::pair<std::string,unsigned long>,Stat> stats;
bool onCsThread(){
    thread_local const bool cs=[]{char name[17]={};prctl(PR_GET_NAME,name);return !std::strcmp(name,"dxvk-cs");}();return cs;
}
long threadFaults(){rusage usage{};getrusage(RUSAGE_THREAD,&usage);return usage.ru_minflt;}
void record(const char* what,unsigned long detail,uint64_t nanos,uint64_t bytes){
    static auto reported=std::chrono::steady_clock::now();static long faultsAt=threadFaults();
    std::lock_guard<std::mutex> lock(guard);auto& s=stats[{what,detail}];++s.count;s.nanos+=nanos;s.bytes+=bytes;
    auto now=std::chrono::steady_clock::now();if(now-reported<std::chrono::seconds(10))return;
    double seconds=std::chrono::duration<double>(now-reported).count();reported=now;
    std::vector<std::pair<uint64_t,std::string>> top;
    for(auto& [k,v]:stats){char line[160];std::snprintf(line,sizeof line,"%s %lx: %.0f/s, %.1f ms/s, %.0f KB/s",k.first.c_str(),k.second,v.count/seconds,v.nanos/1e6/seconds,v.bytes/1024./seconds);top.push_back({v.nanos,line});}
    std::sort(top.rbegin(),top.rend());long faults=threadFaults();
    NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","Driver calls on dxvk-cs (%.0f faults/s):",(faults-faultsAt)/seconds);faultsAt=faults;
    for(size_t i=0;i<top.size()&&i<12;++i)NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","  %s",top[i].second.c_str());
    stats.clear();
}
template<class F> auto timed(const char* what,unsigned long detail,uint64_t bytes,F call){
    if(!onCsThread())return call();
    auto started=std::chrono::steady_clock::now();auto result=call();int error=errno;
    record(what,detail,std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-started).count(),bytes);
    errno=error;return result;
}
// Who asks: the frames of one GPU allocation in 251 (kgsl GPUOBJ_ALLOC), as offsets into their libraries.
void traceAllocation(){
    static std::atomic<unsigned> seen{0},logged{0};if(seen++%251||logged>=60)return;++logged;
    struct Walk{uintptr_t pc[20];int n=0;}walk;
    _Unwind_Backtrace([](_Unwind_Context* context,void* data){auto& w=*static_cast<Walk*>(data);if(w.n>=20)return _URC_END_OF_STACK;
        w.pc[w.n++]=_Unwind_GetIP(context);return _URC_NO_REASON;},&walk);
    std::string line;for(int i=2;i<walk.n;++i){Dl_info where{};char text[96];
        if(dladdr(reinterpret_cast<void*>(walk.pc[i]),&where)&&where.dli_fname){const char* file=std::strrchr(where.dli_fname,'/');
            std::snprintf(text,sizeof text," %s+%lx",file?file+1:where.dli_fname,long(walk.pc[i]-reinterpret_cast<uintptr_t>(where.dli_fbase)));line+=text;}else line+=" ?";}
    NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","GPU allocation from:%s",line.c_str());
}
int ioctlHook(int fd,unsigned long request,...){
    va_list list;va_start(list,request);void* data=va_arg(list,void*);va_end(list);
    if((request&0xffff)==0x0945&&onCsThread())traceAllocation();
    return timed("ioctl",request&0xffffffffu,0,[&]{return ::ioctl(fd,request,data);});
}
void* mmapHook(void* at,size_t size,int prot,int flags,int fd,off_t offset){return timed(fd<0?"mmap anon":"mmap fd",prot,size,[&]{return ::mmap(at,size,prot,flags,fd,offset);});}
int munmapHook(void* at,size_t size){return timed("munmap",0,size,[&]{return ::munmap(at,size);});}
int madviseHook(void* at,size_t size,int advice){return timed("madvise",advice,size,[&]{return ::madvise(at,size,advice);});}
int mprotectHook(void* at,size_t size,int prot){return timed("mprotect",prot,size,[&]{return ::mprotect(at,size,prot);});}
void* memsetHook(void* at,int value,size_t size){return size<4096?std::memset(at,value,size):timed("memset>=4K",0,size,[&]{return std::memset(at,value,size);});}
void* memcpyHook(void* to,const void* from,size_t size){return size<4096?std::memcpy(to,from,size):timed("memcpy>=4K",0,size,[&]{return std::memcpy(to,from,size);});}
void* callocHook(size_t n,size_t size){return n*size<4096?std::calloc(n,size):timed("calloc>=4K",0,n*size,[&]{return std::calloc(n,size);});}
void* mallocHook(size_t size){return size<4096?std::malloc(size):timed("malloc>=4K",0,size,[&]{return std::malloc(size);});}
void patch(const dl_phdr_info* info,unsigned& patched){
    const ElfW(Dyn)* dynamic=nullptr;
    for(int i=0;i<info->dlpi_phnum;++i)if(info->dlpi_phdr[i].p_type==PT_DYNAMIC)dynamic=reinterpret_cast<const ElfW(Dyn)*>(info->dlpi_addr+info->dlpi_phdr[i].p_vaddr);
    if(!dynamic)return;
    const ElfW(Sym)* symbols=nullptr;const char* names=nullptr;const ElfW(Rela)* tables[2]={};size_t counts[2]={};
    for(auto* d=dynamic;d->d_tag!=DT_NULL;++d){auto at=info->dlpi_addr+d->d_un.d_ptr;
        if(d->d_tag==DT_SYMTAB)symbols=reinterpret_cast<const ElfW(Sym)*>(at);else if(d->d_tag==DT_STRTAB)names=reinterpret_cast<const char*>(at);
        else if(d->d_tag==DT_JMPREL)tables[0]=reinterpret_cast<const ElfW(Rela)*>(at);else if(d->d_tag==DT_PLTRELSZ)counts[0]=d->d_un.d_val/sizeof(ElfW(Rela));
        else if(d->d_tag==DT_RELA)tables[1]=reinterpret_cast<const ElfW(Rela)*>(at);else if(d->d_tag==DT_RELASZ)counts[1]=d->d_un.d_val/sizeof(ElfW(Rela));}
    if(!symbols||!names)return;
    const std::pair<const char*,void*> hooks[]={{"ioctl",reinterpret_cast<void*>(ioctlHook)},{"mmap",reinterpret_cast<void*>(mmapHook)},{"mmap64",reinterpret_cast<void*>(mmapHook)},
        {"munmap",reinterpret_cast<void*>(munmapHook)},{"madvise",reinterpret_cast<void*>(madviseHook)},{"mprotect",reinterpret_cast<void*>(mprotectHook)},
        {"memset",reinterpret_cast<void*>(memsetHook)},{"memcpy",reinterpret_cast<void*>(memcpyHook)},{"calloc",reinterpret_cast<void*>(callocHook)},{"malloc",reinterpret_cast<void*>(mallocHook)}};
    const size_t page=size_t(sysconf(_SC_PAGESIZE));
    for(int t=0;t<2;++t)for(size_t i=0;tables[t]&&i<counts[t];++i){
        auto& r=tables[t][i];auto type=ELF64_R_TYPE(r.r_info);if(type!=R_AARCH64_JUMP_SLOT&&type!=R_AARCH64_GLOB_DAT)continue;
        const char* name=names+symbols[ELF64_R_SYM(r.r_info)].st_name;
        for(auto& [wanted,hook]:hooks)if(!std::strcmp(name,wanted)){
            auto slot=info->dlpi_addr+r.r_offset;::mprotect(reinterpret_cast<void*>(slot&~(page-1)),page,PROT_READ|PROT_WRITE);
            *reinterpret_cast<void**>(slot)=hook;++patched;}
    }
}
void install(){
    dl_iterate_phdr([](dl_phdr_info* info,size_t,void*)->int{
        const char* name=info->dlpi_name?info->dlpi_name:"";
        if(!std::strstr(name,"vulkan.")&&!std::strstr(name,"libgsl")&&!std::strstr(name,"libllvm-qgl"))return 0;
        unsigned patched=0;patch(info,patched);NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","Driver call timing: %s, %u imports",name,patched);return 0;
    },nullptr);
}
}
