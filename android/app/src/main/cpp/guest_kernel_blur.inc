// kernel32 entries that Blur's own CRT (the lifted msvcr90.dll), d3dx9_42.dll
// and Blur.exe import and the Most Wanted HLE never needed. Included inside the
// runtime namespace after guest_kernel.inc: same helpers (arg/ret/ptr), same
// stdcall stack contract. Each follows the documented Win32 behaviour for the
// virtual machine this port presents (one user, UTC, code page 1252).

const char* guestModuleName(uint32_t handle);   // guest_modules.inc

// ---- environment: the guest block plus SetEnvironmentVariable overrides ----
std::map<std::string,std::string> envOverrides;   // upper-case name -> value ("" + erased = deleted)
std::set<std::string> envDeleted;
static std::string upperAscii(std::string s){for(auto& c:s)c=char(std::toupper((unsigned char)c));return s;}
static bool lookupEnvironment(const std::string& name,std::string& value){
    auto key=upperAscii(name);
    if(envDeleted.count(key))return false;
    auto o=envOverrides.find(key);if(o!=envOverrides.end()){value=o->second;return true;}
    if(!guestEnvironmentA)return false;
    for(uint32_t p=guestEnvironmentA;;){
        auto entry=guestString(p);if(entry.empty())break;
        auto eq=entry.find('=',1);
        if(eq!=std::string::npos&&upperAscii(entry.substr(0,eq))==key){value=entry.substr(eq+1);return true;}
        p+=uint32_t(entry.size()+1);
    }
    return false;
}
// DWORD GetEnvironmentVariableA(name, buffer, size)
void getEnvironmentVariableA(){
    std::string value;
    if(!lookupEnvironment(guestString(arg(0)),value)){lastError=203;ret(0,3);return;}   // ERROR_ENVVAR_NOT_FOUND
    uint32_t out=arg(1),cap=arg(2);
    if(cap<=value.size()){ret(uint32_t(value.size()+1),3);return;}
    std::memcpy(ptr(out,value.size()+1),value.c_str(),value.size()+1);lastError=0;ret(uint32_t(value.size()),3);
}
// BOOL SetEnvironmentVariableA(name, value) / W
static void setEnvironment(const std::string& name,uint32_t valuePtr,bool wide){
    auto key=upperAscii(name);
    if(!valuePtr){envOverrides.erase(key);envDeleted.insert(key);return;}
    std::string value;
    if(wide){for(uint16_t c:wideString(valuePtr))value.push_back(c<0x80?char(c):'?');}
    else value=guestString(valuePtr);
    envDeleted.erase(key);envOverrides[key]=value;
}
void setEnvironmentVariableA(){setEnvironment(guestString(arg(0)),arg(1),false);ret(1,2);}
void setEnvironmentVariableW(){std::string n;for(uint16_t c:wideString(arg(0)))n.push_back(c<0x80?char(c):'?');setEnvironment(n,arg(1),true);ret(1,2);}

// ---- locale: one en-US locale, ANSI code page 1252, OEM 437 ----
constexpr uint32_t kLcid=0x0409;
void userDefaultLcid(){ret(kLcid,0);}
void userDefaultLangId(){ret(kLcid&0xffff,0);}
void isValidCodePage(){uint32_t cp=arg(0);ret(cp==1252||cp==437||cp==850||cp==65001||cp==20127||cp==28591,1);}
void isValidLocale(){ret(1,2);}
// BOOL EnumSystemLocalesA(proc, flags): the one installed locale.
void enumSystemLocalesA(){
    uint32_t proc=arg(0);
    if(proc){uint32_t text=ansiString("00000409");callGuest(proc,{text});heaps->free(GuestHeaps::process,text);}
    ret(1,2);
}
static bool localeValue(uint32_t type,std::string& value){
    switch(type&0x0fffffffu){
    case 0x0001:value="0409";return true;            // LOCALE_ILANGUAGE
    case 0x0002:value="English (United States)";return true;  // LOCALE_SLANGUAGE
    case 0x0003:value="ENU";return true;             // LOCALE_SABBREVLANGNAME
    case 0x0005:value="1";return true;               // LOCALE_ICOUNTRY
    case 0x0006:value="United States";return true;   // LOCALE_SCOUNTRY
    case 0x0007:value="USA";return true;             // LOCALE_SABBREVCTRYNAME
    case 0x0009:value="0409";return true;            // LOCALE_IDEFAULTLANGUAGE
    case 0x000B:value="437";return true;             // LOCALE_IDEFAULTCODEPAGE
    case 0x000C:value=",";return true;               // LOCALE_SLIST
    case 0x000E:value=".";return true;               // LOCALE_SDECIMAL
    case 0x000F:value=",";return true;               // LOCALE_STHOUSAND
    case 0x0010:value="3;0";return true;             // LOCALE_SGROUPING
    case 0x0011:value="2";return true;               // LOCALE_IDIGITS
    case 0x0014:value="$";return true;               // LOCALE_SCURRENCY
    case 0x0016:value=".";return true;               // LOCALE_SMONDECIMALSEP
    case 0x0017:value=",";return true;               // LOCALE_SMONTHOUSANDSEP
    case 0x0018:value="3;0";return true;             // LOCALE_SMONGROUPING
    case 0x0019:value="2";return true;               // LOCALE_ICURRDIGITS
    case 0x001D:value="/";return true;               // LOCALE_SDATE
    case 0x001E:value=":";return true;               // LOCALE_STIME
    case 0x001F:value="M/d/yyyy";return true;        // LOCALE_SSHORTDATE
    case 0x0020:value="dddd, MMMM d, yyyy";return true;  // LOCALE_SLONGDATE
    case 0x0028:value="AM";return true;              // LOCALE_S1159
    case 0x0029:value="PM";return true;              // LOCALE_S2359
    case 0x1001:value="English";return true;         // LOCALE_SENGLANGUAGE
    case 0x1002:value="United States";return true;   // LOCALE_SENGCOUNTRY
    case 0x1003:value="hh:mm:ss tt";return true;     // LOCALE_STIMEFORMAT
    case 0x1004:value="1252";return true;            // LOCALE_IDEFAULTANSICODEPAGE
    case 0x0059:value="en";return true;              // LOCALE_SISO639LANGNAME
    case 0x005A:value="US";return true;              // LOCALE_SISO3166CTRYNAME
    }
    return false;
}
// int GetLocaleInfoA(lcid, type, buffer, size) / W
static void localeInfo(bool wide){
    uint32_t type=arg(1),out=arg(2),cap=arg(3);std::string value;
    if(!localeValue(type,value)){lastError=1004;ret(0,4);return;}   // ERROR_INVALID_FLAGS
    if(type&0x20000000u){                                           // LOCALE_RETURN_NUMBER
        uint32_t number=uint32_t(std::strtoul(value.c_str(),nullptr,10));
        uint32_t need=wide?2:4;
        if(!cap){ret(need,4);return;}
        if(cap<need){lastError=122;ret(0,4);return;}
        write32(out,number);ret(need,4);return;
    }
    uint32_t need=uint32_t(value.size()+1);
    if(!cap){ret(need,4);return;}
    if(cap<need){lastError=122;ret(0,4);return;}
    for(uint32_t i=0;i<need;++i){
        unsigned char c=i<value.size()?(unsigned char)value[i]:0;
        if(wide){uint16_t w=c;std::memcpy(ptr(out+i*2,2),&w,2);}else *static_cast<unsigned char*>(ptr(out+i,1))=c;
    }
    ret(need,4);
}
void getLocaleInfoA(){localeInfo(false);}
void getLocaleInfoW(){localeInfo(true);}
// Character classes of code page 1252 (CT_CTYPE1 bits).
static uint16_t ctype1(unsigned char c){
    uint16_t t=0;
    if(c<0x20||c==0x7f)t|=0x20;                                   // C1_CNTRL
    if(c==' '||c=='\t'||c=='\n'||c=='\r'||c=='\v'||c=='\f'||c==0xa0)t|=0x08;   // C1_SPACE
    if(c==' '||c=='\t'||c==0xa0)t|=0x40;                          // C1_BLANK
    if(c>='0'&&c<='9')t|=0x04|0x80;                               // C1_DIGIT|C1_XDIGIT
    if((c>='a'&&c<='f')||(c>='A'&&c<='F'))t|=0x80;
    bool upper=(c>='A'&&c<='Z')||(c>=0xc0&&c<=0xde&&c!=0xd7)||c==0x8a||c==0x8c||c==0x8e||c==0x9f;
    bool lower=(c>='a'&&c<='z')||(c>=0xdf&&c!=0xf7)||c==0x9a||c==0x9c||c==0x9e||c==0x83||c==0xaa||c==0xb5||c==0xba;
    if(upper)t|=0x01|0x100;
    if(lower)t|=0x02|0x100;
    if(!t&&c>0x20&&c!=0x7f&&c!=0x81&&c!=0x8d&&c!=0x8f&&c!=0x90&&c!=0x9d)t|=0x10;   // C1_PUNCT
    return t;
}
// BOOL GetStringTypeA(lcid, infoType, src, count, charType)
void getStringTypeA(){
    uint32_t type=arg(1),src=arg(2),out=arg(4);int32_t count=int32_t(arg(3));
    if(count<0)count=int32_t(guestString(src).size()+1);
    for(int32_t i=0;i<count;++i){
        unsigned char c=*static_cast<unsigned char*>(ptr(src+uint32_t(i),1));
        uint16_t v=type==1?ctype1(c):0;                        // CT_CTYPE2/3: no extra classes
        std::memcpy(ptr(out+uint32_t(i)*2,2),&v,2);
    }
    ret(1,5);
}
// int LCMapStringA(lcid, flags, src, srcCount, dst, dstCount)
static unsigned char lower1252(unsigned char c){if((c>='A'&&c<='Z')||(c>=0xc0&&c<=0xde&&c!=0xd7))return c+32;if(c==0x8a||c==0x8c||c==0x8e)return c+0x10;if(c==0x9f)return 0xff;return c;}
static unsigned char upper1252(unsigned char c){if((c>='a'&&c<='z')||(c>=0xe0&&c<=0xfe&&c!=0xf7))return c-32;if(c==0x9a||c==0x9c||c==0x9e)return c-0x10;if(c==0xff)return 0x9f;return c;}
void lcMapStringA(){
    uint32_t flags=arg(1),src=arg(2),dst=arg(4);int32_t count=int32_t(arg(3)),cap=int32_t(arg(5));
    if(count<0)count=int32_t(guestString(src).size()+1);
    if(!cap){ret(uint32_t(count),6);return;}
    if(cap<count){lastError=122;ret(0,6);return;}
    for(int32_t i=0;i<count;++i){
        unsigned char c=*static_cast<unsigned char*>(ptr(src+uint32_t(i),1));
        if(flags&0x100)c=lower1252(c);else if(flags&0x200)c=upper1252(c);   // LCMAP_LOWERCASE / UPPERCASE
        *static_cast<unsigned char*>(ptr(dst+uint32_t(i),1))=c;
    }
    ret(uint32_t(count),6);
}
void isDbcsLeadByteEx(){ret(0,2);}   // code page 1252 has no lead bytes

// ---- console: the game has none; writes go to the log ----
void consoleCp(){ret(437,0);}
void writeConsoleA(){
    uint32_t text=arg(1),count=arg(2),written=arg(3);
    std::string line(static_cast<const char*>(ptr(text,count)),count);
    NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","Guest console: %s",line.c_str());
    if(written)write32(written,count);ret(1,5);
}
void writeConsoleW(){
    uint32_t text=arg(1),count=arg(2),written=arg(3);std::string line;
    for(uint32_t i=0;i<count;++i){uint16_t c;std::memcpy(&c,ptr(text+i*2,2),2);line.push_back(c<0x80?char(c):'?');}
    NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","Guest console: %s",line.c_str());
    if(written)write32(written,count);ret(1,5);
}
void readConsoleNothing(){if(arg(3))write32(arg(3),0);lastError=6;ret(0,5);}   // ReadConsoleA/W: no console handle
void consoleInputEventsNone(){if(arg(1))write32(arg(1),0);ret(1,2);}          // GetNumberOfConsoleInputEvents
void peekConsoleInputNone(){if(arg(3))write32(arg(3),0);ret(1,4);}            // Peek/ReadConsoleInputA/W
void returnTrue1(){ret(1,1);}
void returnTrue2(){ret(1,2);}

// ---- command line, module path (wide) ----
void commandLineW(){
    static uint32_t wide=0;
    if(!wide)wide=utf16String(guestCommandLine?guestString(guestCommandLine):std::string("\"C:\\blur\\Blur.exe\""));
    ret(wide,0);
}
void moduleFileNameW(){
    uint32_t module=arg(0),out=arg(1),capacity=arg(2);
    std::string path;
    if(!module||module==imageBase)path="C:\\blur\\Blur.exe";
    else if(const char* name=guestModuleName(module))path=std::string("C:\\blur\\")+name;
    else{lastError=126;ret(0,3);return;}
    uint32_t count=std::min(capacity,uint32_t(path.size()));
    for(uint32_t i=0;i<count;++i){uint16_t c=(unsigned char)path[i];std::memcpy(ptr(out+i*2,2),&c,2);}
    if(capacity>count){uint16_t z=0;std::memcpy(ptr(out+count*2,2),&z,2);}else lastError=122;
    ret(count,3);
}

// ---- Global*/Local*: fixed blocks from the process heap (handle == pointer) ----
void globalAlloc(){uint32_t flags=arg(0),bytes=arg(1);ret(heaps->alloc(GuestHeaps::process,(flags&0x40)?8:0,bytes?bytes:1),2);}  // GMEM_ZEROINIT
void globalFree(){if(arg(0))heaps->free(GuestHeaps::process,arg(0));ret(0,1);}
void globalLock(){ret(arg(0),1);}
void globalUnlock(){ret(1,1);}

// ---- strings ----
void lstrlenA(){ret(arg(0)?uint32_t(guestString(arg(0)).size()):0,1);}
void lstrlenW(){ret(arg(0)?uint32_t(wideString(arg(0)).size()):0,1);}
void lstrcmpA(){auto a=guestString(arg(0)),b=guestString(arg(1));int r=std::strcmp(a.c_str(),b.c_str());ret(uint32_t(r<0?-1:r>0?1:0),2);}

// ---- threads / sync ----
// LONG InterlockedExchangeAdd(target, value): guest threads run one at a time.
void interlockedExchangeAdd(){uint32_t target=arg(0),old=read32(target);write32(target,old+arg(1));ret(old,2);}
// SwitchToThread: Blur's time-critical sound thread spins on it while idle; one
// millisecond off the machine lets the loading threads run (its ring is 340 ms).
void switchToThread(){checkGuestProgress();yieldGuestMachine(1);ret(1,0);}
// HANDLE OpenMutexA/OpenEventA(access, inherit, name): a fresh machine has no
// such named object from another process.
void openNamedNone(){lastError=2;ret(0,3);}

// ---- memory / heap queries ----
// SIZE_T VirtualQuery(address, info, length): every guest address the CRT asks
// about is committed read/write memory of this process.
void virtualQuery(){
    uint32_t address=arg(0),info=arg(1),length=arg(2);
    if(length<28){lastError=24;ret(0,3);return;}
    uint32_t page=address&~0xfffu;
    write32(info,page);write32(info+4,page);write32(info+8,4);write32(info+12,0x1000);
    write32(info+16,0x1000);write32(info+20,4);write32(info+24,0x20000);   // MEM_COMMIT, PAGE_READWRITE, MEM_PRIVATE
    ret(28,3);
}
void heapCompact(){ret(0x100000,2);}
void heapWalkEnd(){lastError=259;ret(0,2);}   // ERROR_NO_MORE_ITEMS

// ---- time / system ----
void localTime(){
    uint32_t out=arg(0);time_t now=time(nullptr);tm t{};localtime_r(&now,&t);
    timeval tv;gettimeofday(&tv,nullptr);
    uint16_t f[8]={uint16_t(t.tm_year+1900),uint16_t(t.tm_mon+1),uint16_t(t.tm_wday),uint16_t(t.tm_mday),
                   uint16_t(t.tm_hour),uint16_t(t.tm_min),uint16_t(t.tm_sec),uint16_t(tv.tv_usec/1000)};
    std::memcpy(ptr(out,16),f,16);ret(0,1);
}
void computerNameA(){
    const std::string name="BLUR-ANDROID";uint32_t out=arg(0),size=arg(1);uint32_t cap=read32(size);
    if(cap<=name.size()){write32(size,uint32_t(name.size()+1));lastError=111;ret(0,2);return;}
    std::memcpy(ptr(out,name.size()+1),name.c_str(),name.size()+1);write32(size,uint32_t(name.size()));ret(1,2);
}
void tempPathA(){
    const std::string p="C:\\blur\\temp\\";uint32_t cap=arg(0),out=arg(1);
    if(cap<=p.size()){ret(uint32_t(p.size()+1),2);return;}
    std::memcpy(ptr(out,p.size()+1),p.c_str(),p.size()+1);ret(uint32_t(p.size()),2);
}
void tempPathW(){
    const std::string p="C:\\blur\\temp\\";uint32_t cap=arg(0),out=arg(1);
    if(cap<=p.size()){ret(uint32_t(p.size()+1),2);return;}
    for(uint32_t i=0;i<=p.size();++i){uint16_t c=i<p.size()?(unsigned char)p[i]:0;std::memcpy(ptr(out+i*2,2),&c,2);}
    ret(uint32_t(p.size()),2);
}
void debugBreakIgnored(){NFS_RUNTIME_LOG(ANDROID_LOG_WARN,"BLUR","Guest DebugBreak from %08x (no debugger: ignored)",g_cur_func);ret(0,0);}

// ---- current directory ----
// The directory only changes what relative paths mean to the guest; the file
// layer maps the game folder (C:\blur) to the device. A request outside it is
// recorded too: Windows accepts any existing directory.
static std::string joinGuestPath(const std::string& base,std::string path){
    for(auto& c:path)if(c=='/')c='\\';
    if(path.size()>=2&&path[1]==':')return path;
    if(!path.empty()&&path[0]=='\\')return base.substr(0,2)+path;
    std::string out=base;if(out.empty()||out.back()!='\\')out+='\\';out+=path;return out;
}
static std::string normalizeGuestPath(const std::string& path){
    std::vector<std::string> parts;std::string drive=path.substr(0,2),cur;
    for(size_t i=2;i<=path.size();++i){
        if(i==path.size()||path[i]=='\\'){
            if(cur==".."){if(!parts.empty())parts.pop_back();}else if(!cur.empty()&&cur!=".")parts.push_back(cur);
            cur.clear();
        }else cur.push_back(path[i]);
    }
    std::string out=drive;for(auto& p:parts){out+='\\';out+=p;}
    if(out.size()==2)out+='\\';
    return out;
}
static void setCurrent(const std::string& path){guestCurrentDirectory=normalizeGuestPath(joinGuestPath(guestCurrentDirectory,path));}
void setCurrentDirectoryA(){setCurrent(guestString(arg(0)));NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","Guest current directory: %s",guestCurrentDirectory.c_str());ret(1,1);}
void setCurrentDirectoryW(){std::string p;for(uint16_t c:wideString(arg(0)))p.push_back(c<0x80?char(c):'?');setCurrent(p);ret(1,1);}
void currentDirectoryW(){
    const std::string& p=guestCurrentDirectory;uint32_t cap=arg(0),out=arg(1);
    if(cap<=p.size()){ret(uint32_t(p.size()+1),2);return;}
    for(uint32_t i=0;i<=p.size();++i){uint16_t c=i<p.size()?(unsigned char)p[i]:0;std::memcpy(ptr(out+i*2,2),&c,2);}
    ret(uint32_t(p.size()),2);
}

// ---- SignalObjectAndWait ----
// Runs another HLE entry with its own stdcall frame built below the guest esp
// (as the Winsock self-test's invoke does), so the existing event, mutex,
// semaphore and wait code is reused as is. The wait may hand the machine to
// other guest threads; esp is per-thread state and comes back with it.
static uint32_t callHle(recomp_func_t function,std::initializer_list<uint32_t> args){
    uint32_t saved=g_esp,frame=(saved-64)&~3u;
    write32(frame,0);uint32_t i=0;for(auto value:args)write32(frame+4+4*i++,value);
    g_esp=frame;function();uint32_t result=g_eax;g_esp=saved;return result;
}
// DWORD SignalObjectAndWait(signal, wait, milliseconds, alertable)
void signalObjectAndWait(){
    uint32_t toSignal=arg(0),toWait=arg(1),ms=arg(2);
    uint32_t ok;
    if(eventHandles.count(toSignal))ok=callHle(setEvent,{toSignal});
    else if(mutexHandles.count(toSignal))ok=callHle(releaseMutex,{toSignal});
    else if(semaphoreHandles.count(toSignal))ok=callHle(releaseSemaphore,{toSignal,1,0});
    else{lastError=6;ret(0xffffffffu,4);return;}               // WAIT_FAILED: not a signalable handle
    if(!ok){ret(0xffffffffu,4);return;}                          // e.g. a mutex this thread does not own
    ret(callHle(waitThread,{toWait,ms}),4);
}

// ---- overlapped file I/O: every read completes inside ReadFile (guest_files.inc) ----
// BOOL GetOverlappedResult(file, overlapped, transferred, wait)
void getOverlappedResult(){
    uint32_t overlapped=arg(1),transferred=arg(2);
    if(!overlapped){lastError=87;ret(0,4);return;}
    uint32_t status=read32(overlapped),bytes=read32(overlapped+4);
    if(transferred)write32(transferred,bytes);
    if(status==0xC0000011u){lastError=38;ret(0,4);return;}   // STATUS_END_OF_FILE -> ERROR_HANDLE_EOF
    if(status){lastError=31;ret(0,4);return;}
    ret(1,4);
}
void cancelIo(){ret(1,1);}   // nothing is ever pending

const std::map<std::string,recomp_func_t> blurKernelFunctions={
    {"GetOverlappedResult",getOverlappedResult},{"CancelIo",cancelIo},{"SignalObjectAndWait",signalObjectAndWait},
    {"SetCurrentDirectoryA",setCurrentDirectoryA},{"SetCurrentDirectoryW",setCurrentDirectoryW},{"GetCurrentDirectoryW",currentDirectoryW},
    {"GetEnvironmentVariableA",getEnvironmentVariableA},{"SetEnvironmentVariableA",setEnvironmentVariableA},
    {"SetEnvironmentVariableW",setEnvironmentVariableW},
    {"GetUserDefaultLCID",userDefaultLcid},{"GetUserDefaultLangID",userDefaultLangId},
    {"IsValidCodePage",isValidCodePage},{"IsValidLocale",isValidLocale},{"EnumSystemLocalesA",enumSystemLocalesA},
    {"GetLocaleInfoA",getLocaleInfoA},{"GetLocaleInfoW",getLocaleInfoW},{"GetStringTypeA",getStringTypeA},
    {"LCMapStringA",lcMapStringA},{"IsDBCSLeadByteEx",isDbcsLeadByteEx},
    {"GetConsoleCP",consoleCp},{"GetConsoleOutputCP",consoleCp},{"WriteConsoleA",writeConsoleA},{"WriteConsoleW",writeConsoleW},
    {"ReadConsoleA",readConsoleNothing},{"ReadConsoleW",readConsoleNothing},
    {"GetNumberOfConsoleInputEvents",consoleInputEventsNone},{"PeekConsoleInputA",peekConsoleInputNone},
    {"ReadConsoleInputA",peekConsoleInputNone},{"ReadConsoleInputW",peekConsoleInputNone},
    {"SetConsoleMode",returnTrue2},{"SetConsoleCtrlHandler",returnTrue2},{"FlushConsoleInputBuffer",returnTrue1},
    {"SetStdHandle",returnTrue2},
    {"GetCommandLineW",commandLineW},{"GetModuleFileNameW",moduleFileNameW},
    {"GlobalAlloc",globalAlloc},{"GlobalFree",globalFree},{"GlobalLock",globalLock},{"GlobalUnlock",globalUnlock},
    {"LocalAlloc",globalAlloc},{"LocalFree",globalFree},{"LocalLock",globalLock},{"LocalUnlock",globalUnlock},
    {"lstrlenA",lstrlenA},{"lstrlenW",lstrlenW},{"lstrcmpA",lstrcmpA},
    {"InterlockedExchangeAdd",interlockedExchangeAdd},{"SwitchToThread",switchToThread},
    {"OpenMutexA",openNamedNone},{"OpenEventA",openNamedNone},
    {"VirtualQuery",virtualQuery},{"HeapCompact",heapCompact},{"HeapWalk",heapWalkEnd},
    {"GetLocalTime",localTime},{"GetComputerNameA",computerNameA},{"GetTempPathA",tempPathA},{"GetTempPathW",tempPathW},
    {"DebugBreak",debugBreakIgnored},
};
