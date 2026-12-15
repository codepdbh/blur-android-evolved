std::string guestWorkingDirectory="C:\\blur";
void logicalDrives(){ret(4,0);}
void driveType(){auto path=lower(guestString(arg(0)));ret(path.empty()||path.rfind("c:",0)==0?3:1,1);}
uint32_t fileError(){switch(errno){case ENOENT:return 2;case EACCES:case EPERM:return 5;case EEXIST:return 80;case ENOSPC:return 112;case EBADF:return 6;default:return 1;}}
std::filesystem::path gamePath(std::string guest){
    // "C:" / "C:name": relative to the current directory of that drive, the way
    // the CRT's _fullpath asks for it (GetFullPathNameA("C:.")). Without this
    // it read as a path outside the game folder and every pak was "missing".
    if(guest.size()>=2&&guest[1]==':'&&std::isalpha((unsigned char)guest[0])&&(guest.size()==2||(guest[2]!='\\'&&guest[2]!='/'))){
        std::string rest=guest.substr(2);guest=guestWorkingDirectory;
        if(!rest.empty()){if(guest.back()!='\\')guest+='\\';guest+=rest;}
    }
    std::replace(guest.begin(),guest.end(),'\\','/');auto normalized=lower(guest);
    if(normalized=="c:/blur")guest.clear();
    else if(normalized.rfind("c:/blur/",0)==0)guest=guest.substr(8);
    else if(guest.find(':')!=std::string::npos||guest.rfind("//",0)==0){
        // Outside the game folder (Most Wanted probes C:\bin.dat): a sandbox under
        // blur/_outside, so a read finds nothing, as on a PC without the file.
        std::string flat;for(char c:guest)flat+=(c==':'||c=='/')?'_':c;
        static unsigned logged=0;if(++logged<=8)NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","Guest path outside the game folder: %s -> _outside/%s",guest.c_str(),flat.c_str());
        return std::filesystem::path(hostGameRoot)/"_outside"/flat;
    }
    else {if(!guest.empty()&&guest.front()=='/')guest.erase(0,1);else{auto current=guestWorkingDirectory.substr(7);std::replace(current.begin(),current.end(),'\\','/');if(!current.empty())guest=current+"/"+guest;}}
    auto relative=std::filesystem::path(guest).lexically_normal();for(const auto& part:relative)if(part=="..")throw GuestStop("Guest path leaves the game folder: "+guest);
    auto result=std::filesystem::path(hostGameRoot);
    for(const auto& part:relative){if(part==".")continue;std::error_code error;bool found=false;
        for(auto& entry:std::filesystem::directory_iterator(result,error))if(lower(entry.path().filename().string())==lower(part.string())){result=entry.path();found=true;break;}
        if(!found)result/=part;
    }
    auto root=std::filesystem::weakly_canonical(hostGameRoot);auto resolved=std::filesystem::weakly_canonical(result);
    auto check=resolved.lexically_relative(root);for(const auto& part:check)if(part=="..")throw GuestStop("Guest symlink leaves data root");return resolved;
}
std::map<uint32_t,int> fileHandles;uint32_t nextFileHandle=0xf0060000;
// Blur's UI language: at startup (0x0073D2B2) the game probes "<Language>.txt"
// in its folder for 14 names and uses the first that exists. The launcher's
// choice is presented as the only marker: the chosen one reads as an empty
// file, every other marker (including the player's own Spanish.txt) as absent.
// The player's files are not touched. Returns 1 present, -1 hidden, 0 normal.
int languageMarker(const std::filesystem::path& path){
    static const char* const markers[]={"english.txt","french.txt","italian.txt","german.txt","spanish.txt",
        "dutch.txt","swedish.txt","danish.txt","norwegian.txt","finnish.txt","polish.txt","russian.txt",
        "portuguese.txt","japanese.txt"};
    auto name=lower(path.filename().string());
    if(std::find_if(std::begin(markers),std::end(markers),[&](const char* m){return name==m;})==std::end(markers))return 0;
    if(std::filesystem::weakly_canonical(path.parent_path())!=std::filesystem::weakly_canonical(hostGameRoot))return 0;
    return name==lower(guestLanguage)+".txt"?1:-1;
}
bool discCheckSwitch(const std::filesystem::path& path){return languageMarker(path)>0;}
bool closeGuestFile(uint32_t handle){auto file=fileHandles.find(handle);if(file==fileHandles.end())return false;::close(file->second);fileHandles.erase(file);return true;}
void fileType(){
    uint32_t handle=arg(0);
    if(handle>=0xf0000200u&&handle<=0xf0000208u){ret(2,1);return;}
    if(fileHandles.find(handle)!=fileHandles.end()){ret(1,1);return;}
    lastError=6;ret(0,1);
}
void longPath(){
    auto path=gamePath(guestString(arg(0)));std::error_code error;if(!std::filesystem::exists(path,error)){lastError=2;ret(0,3);return;}
    auto relative=path.lexically_relative(std::filesystem::weakly_canonical(hostGameRoot)).string();
    std::string result="C:\\blur";if(relative!="."&&!relative.empty())result+="\\"+relative;std::replace(result.begin(),result.end(),'/','\\');
    if(arg(2)<=result.size()){ret(result.size()+1,3);return;}std::memcpy(ptr(arg(1),result.size()+1),result.c_str(),result.size()+1);ret(result.size(),3);
}
void createFile(){
    auto guestName=guestString(arg(0));
    auto path=gamePath(guestName);uint32_t access=arg(1),disposition=arg(4),flags=arg(5);
    (void)flags;  // FILE_FLAG_OVERLAPPED: reads complete at once (readFile), as Blur's pak reads do on Windows
    int options=access&0x40000000u?(access&0x80000000u?O_RDWR:O_WRONLY):O_RDONLY;
    switch(disposition){case 1:options|=O_CREAT|O_EXCL;break;case 2:options|=O_CREAT|O_TRUNC;break;case 3:break;case 4:options|=O_CREAT;break;case 5:options|=O_TRUNC;break;default:lastError=87;ret(UINT32_MAX,7);return;}
    if(languageMarker(path)<0){lastError=2;ret(UINT32_MAX,7);return;}
    bool existed=std::filesystem::exists(path);
    int descriptor=disposition==3&&!(access&0x40000000u)&&discCheckSwitch(path) ? ::open("/dev/null",O_RDONLY|O_CLOEXEC) : ::open(path.c_str(),options|O_CLOEXEC,0600);
    NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","Guest file %s -> %s access=%x disposition=%u flags=%x",guestName.c_str(),path.filename().string().c_str(),access,disposition,flags);
    if(descriptor<0){lastError=fileError();ret(UINT32_MAX,7);return;}uint32_t handle=nextFileHandle++;fileHandles.emplace(handle,descriptor);lastError=(disposition==2||disposition==4)&&existed?183:0;ret(handle,7);
}
void readFile(){
    auto file=fileHandles.find(arg(0));
    if(file==fileHandles.end()){
        static unsigned logged=0;if(++logged<=20)NFS_RUNTIME_LOG(ANDROID_LOG_WARN,"BLUR","ReadFile on unknown handle %08x (n=%u, ovl %08x) from %08x",arg(0),arg(2),arg(4),g_cur_func);
        lastError=6;ret(0,5);return;
    }
    if(uint32_t overlapped=arg(4)){
        // Overlapped read: done now, at the OVERLAPPED offset, and reported as an
        // operation that completed synchronously (Internal = STATUS_SUCCESS,
        // InternalHigh = bytes, event signaled); at or past the end of the file
        // Windows fails it with ERROR_HANDLE_EOF.
        uint64_t offset=uint64_t(read32(overlapped+8))|(uint64_t(read32(overlapped+12))<<32);
        auto* target=static_cast<uint8_t*>(ptr(arg(1),arg(2)));uint32_t total=0;
        const int descriptor=file->second;const uint32_t wanted=arg(2);int failure=0;
        {MachineReleased parallel;while(total<wanted){
            ssize_t count=::pread(descriptor,target+total,wanted-total,off_t(offset+total));
            if(count<0){if(errno==EINTR)continue;failure=errno;break;}
            if(!count)break;
            total+=uint32_t(count);
        }}
        if(failure){errno=failure;lastError=fileError();ret(0,5);return;}
        // A handle opened without FILE_FLAG_OVERLAPPED (Blur's paks: NO_BUFFERING
        // only) still takes an OVERLAPPED for its offset, and Windows then leaves
        // the file pointer after the bytes read; a later plain ReadFile continues there.
        ::lseek(descriptor,off_t(offset+total),SEEK_SET);
        {static unsigned logged=0;if(++logged<=400||logged%50==0){
            char link[64],name[512]={};std::snprintf(link,sizeof link,"/proc/self/fd/%d",file->second);
            ssize_t length=::readlink(link,name,sizeof name-1);const char* base=length>0?std::strrchr(name,'/'):nullptr;
            NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","READ #%u t%u %s @%llu n=%u got=%u",logged,guestThreadId,base?base+1:"?",(unsigned long long)offset,unsigned(arg(2)),total);}}
        write32(overlapped,total||!arg(2)?0u:0xC0000011u);write32(overlapped+4,total);   // STATUS_SUCCESS / STATUS_END_OF_FILE
        if(uint32_t event=read32(overlapped+16)){auto e=eventHandles.find(event);if(e!=eventHandles.end()){e->second->signaled=true;signalGuestObject(e->second.get());}}
        if(arg(3))write32(arg(3),total);
        if(!total&&arg(2)){lastError=38;ret(0,5);return;}   // ERROR_HANDLE_EOF
        lastError=0;ret(1,5);return;
    }
    // ReadFile on a Windows disk file returns everything up to the end of the file;
    // read() on Android's shared storage (FUSE) may return less, and the game used the
    // rest of its buffer as loaded data (chunk walks and string reads off the end of
    // guest memory a few seconds after start or while streaming the world).
    if(arg(3))write32(arg(3),0);
    auto* target=static_cast<uint8_t*>(ptr(arg(1),arg(2)));uint32_t total=0;off_t start=::lseek(file->second,0,SEEK_CUR);
    while(total<arg(2)){
        ssize_t count=::read(file->second,target+total,arg(2)-total);
        if(count<0){if(errno==EINTR)continue;lastError=fileError();ret(0,5);return;}
        if(!count)break;
        total+=uint32_t(count);
    }
    // Reads that stop before the end of the file, for crash reports where the game
    // then walked data it did not get (MW intro cinematics on a Moto g54, U2 0x5811C0).
    // Reading past the end, which the games do all the time, is not logged.
    {static unsigned logged=0;if(++logged<=400||logged%50==0){
        char link[64],name[512]={};std::snprintf(link,sizeof link,"/proc/self/fd/%d",file->second);
        ssize_t length=::readlink(link,name,sizeof name-1);const char* base=length>0?std::strrchr(name,'/'):nullptr;
        NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","READ #%u t%u %s @%lld n=%u got=%u (plain)",logged,guestThreadId,base?base+1:"?",(long long)start,unsigned(arg(2)),total);}}
    struct stat status{};
    if(total<arg(2)&&!fstat(file->second,&status)&&start>=0&&total<uint64_t(status.st_size>start?status.st_size-start:0)){static unsigned logged=0;
        if(++logged<=24){char link[64],name[512]={};std::snprintf(link,sizeof link,"/proc/self/fd/%d",file->second);
            ssize_t length=::readlink(link,name,sizeof name-1);const char* base=length>0?std::strrchr(name,'/'):nullptr;
            NFS_RUNTIME_LOG(ANDROID_LOG_WARN,"BLUR","Guest ReadFile short: %s wanted %u at %lld, got %u, file size %lld",
                base?base+1:"?",unsigned(arg(2)),(long long)start,unsigned(total),(long long)status.st_size);}}
    if(arg(3))write32(arg(3),total);ret(1,5);
}
void writeFile(){
    if(arg(4))throw GuestStop("Overlapped WriteFile pending");
    if(!arg(3)||!memory->writable(arg(3),4)){lastError=87;ret(0,5);return;}write32(arg(3),0);
    // GetStdHandle's output and error handles: the CRT's printf output goes to the log.
    if(arg(0)==0xf0000204u||arg(0)==0xf0000208u){
        if(!memory->readable(arg(1),arg(2))){lastError=1784;ret(0,5);return;}
        std::string text(static_cast<const char*>(ptr(arg(1),arg(2))),arg(2));while(!text.empty()&&(text.back()=='\n'||text.back()=='\r'))text.pop_back();
        // A race load prints thousands of identical asset warnings: the first
        // lines in full, then one line per thousand.
        static unsigned printed=0;
        if(!text.empty()&&(++printed<=64||printed%1000==0))NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","Guest console (%u): %s",printed,text.c_str());
        write32(arg(3),arg(2));ret(1,5);return;
    }
    auto file=fileHandles.find(arg(0));if(file==fileHandles.end()){lastError=6;ret(0,5);return;}
    if(!memory->readable(arg(1),arg(2))){lastError=1784;ret(0,5);return;}
    auto* source=static_cast<const uint8_t*>(ptr(arg(1),arg(2)));uint32_t total=0;
    while(total<arg(2)){
        ssize_t count=::write(file->second,source+total,arg(2)-total);
        if(count<0){if(errno==EINTR)continue;lastError=fileError();ret(0,5);return;}
        total+=uint32_t(count);
    }
    write32(arg(3),total);ret(1,5);
}
void flushFileBuffers(){auto file=fileHandles.find(arg(0));if(file==fileHandles.end()){lastError=6;ret(0,1);return;}
    int result;do{result=::fsync(file->second);}while(result&&errno==EINTR);if(result){lastError=fileError();ret(0,1);return;}ret(1,1);
}
void setEndOfFile(){auto file=fileHandles.find(arg(0));if(file==fileHandles.end()){lastError=6;ret(0,1);return;}
    auto position=::lseek(file->second,0,SEEK_CUR);if(position<0||::ftruncate(file->second,position)){lastError=fileError();ret(0,1);return;}ret(1,1);
}
void fileSize(){auto file=fileHandles.find(arg(0));struct stat status{};if(file==fileHandles.end()){lastError=6;ret(UINT32_MAX,2);return;}if(fstat(file->second,&status)){lastError=fileError();ret(UINT32_MAX,2);return;}uint64_t size=status.st_size;if(arg(1))write32(arg(1),size>>32);lastError=0;ret(size,2);}
void fileAttributes(){
    {static unsigned logged=0;if(++logged<=40){auto requested=guestString(arg(0));auto mapped=gamePath(requested);struct stat st{};
        NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","GetFileAttributesA(\"%s\") -> %s %s",requested.c_str(),mapped.c_str(),stat(mapped.c_str(),&st)?"missing":"exists");}}
    auto path=gamePath(guestString(arg(0)));struct stat status{};if(discCheckSwitch(path)){ret(0x20,1);return;}if(languageMarker(path)<0){lastError=2;ret(UINT32_MAX,1);return;}if(stat(path.c_str(),&status)){lastError=fileError();ret(UINT32_MAX,1);return;}ret(S_ISDIR(status.st_mode)?0x10:0x20,1);}
void setFilePointer(){
    auto file=fileHandles.find(arg(0));if(file==fileHandles.end()){lastError=6;ret(UINT32_MAX,4);return;}
    uint32_t method=arg(3),high=arg(2);if(method>2){lastError=87;ret(UINT32_MAX,4);return;}
    int64_t distance=int32_t(arg(1));if(high){uint64_t bits=(uint64_t(read32(high))<<32)|arg(1);std::memcpy(&distance,&bits,8);}
    off_t result=::lseek(file->second,off_t(distance),method==0?SEEK_SET:method==1?SEEK_CUR:SEEK_END);
    if(result<0){lastError=errno==EINVAL?131:fileError();ret(UINT32_MAX,4);return;}
    if(!high&&uint64_t(result)>UINT32_MAX){lastError=87;ret(UINT32_MAX,4);return;}
    if(high)write32(high,uint64_t(result)>>32);lastError=0;ret(uint32_t(result),4);
}
// Keep Windows profile folders alongside the user's game data on Android.
void shellFolderPath(){
    uint32_t folder=arg(1),out=arg(4);if(!out||!memory->writable(out,260)){ret(0x80070057u,5);return;}
    *static_cast<char*>(ptr(out,1))=0;
    if(arg(2)||arg(3)>1||(folder&~0xc0ffu)){ret(0x80070057u,5);return;}
    std::string suffix;switch(folder&0xff){case 0x1c:suffix="AppData\\Local";break;case 0x1a:suffix="AppData\\Roaming";break;case 5:suffix="Documents";break;default:ret(0x80070057u,5);return;}
    std::string logical="C:\\blur\\"+suffix;auto path=gamePath(logical);std::error_code error;
    if(folder&0x8000)std::filesystem::create_directories(path,error);
    if(error){ret(0x80070005u,5);return;}
    if(!(folder&0x4000)&&!std::filesystem::is_directory(path,error)){ret(0x80070003u,5);return;}
    std::memcpy(ptr(out,logical.size()+1),logical.c_str(),logical.size()+1);
    NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","Guest profile folder %s",logical.c_str());ret(0,5);
}
struct GuestFileSearch {std::vector<std::filesystem::path> paths;size_t next=0;};
std::map<uint32_t,GuestFileSearch> fileSearches;uint32_t nextSearchHandle=0xf0070000;
bool filePatternMatches(std::string pattern,std::string name){
    pattern=lower(pattern);name=lower(name);if(pattern=="*.*")pattern="*";
    size_t p=0,n=0,star=std::string::npos,retry=0;
    while(n<name.size()){
        if(p<pattern.size()&&(pattern[p]=='?'||pattern[p]==name[n])){++p;++n;}
        else if(p<pattern.size()&&pattern[p]=='*'){star=p++;retry=n;}
        else if(star!=std::string::npos){p=star+1;n=++retry;}else return false;
    }while(p<pattern.size()&&pattern[p]=='*')++p;return p==pattern.size();
}
bool writeFindData(uint32_t out,const std::filesystem::path& path){
    if(!out||!memory->writable(out,320)){lastError=87;return false;}
    struct stat status{};if(::stat(path.c_str(),&status)){lastError=fileError();return false;}
    auto name=path.filename().string();if(name.size()>=260){lastError=206;return false;}
    std::memset(ptr(out,320),0,320);write32(out,S_ISDIR(status.st_mode)?0x10:0x20);
    auto time=[&](uint32_t offset,int64_t seconds){uint64_t ticks=(seconds+11644473600ll)*10000000ull;std::memcpy(ptr(out+offset,8),&ticks,8);};
    time(4,status.st_ctime);time(12,status.st_atime);time(20,status.st_mtime);
    uint64_t size=S_ISDIR(status.st_mode)?0:uint64_t(status.st_size);write32(out+28,size>>32);write32(out+32,uint32_t(size));
    std::memcpy(ptr(out+44,name.size()+1),name.c_str(),name.size()+1);return true;
}
void findFirstFile(){
    auto requested=guestString(arg(0));std::replace(requested.begin(),requested.end(),'\\','/');
    if(requested.empty()||requested.back()=='/'){lastError=123;ret(UINT32_MAX,2);return;}
    auto separator=requested.find_last_of('/');auto pattern=requested.substr(separator==std::string::npos?0:separator+1);
    auto directory=gamePath(separator==std::string::npos?".":requested.substr(0,separator));
    std::error_code error;GuestFileSearch search;
    if(std::filesystem::is_directory(directory,error))for(const char* dot:{".",".."})if(filePatternMatches(pattern,dot))search.paths.push_back(directory/dot);
    for(auto& entry:std::filesystem::directory_iterator(directory,error)){
        if(!filePatternMatches(pattern,entry.path().filename().string()))continue;
        // Apply the same containment check used for ordinary file opens.
        auto logical="C:/blur/"+entry.path().lexically_relative(std::filesystem::weakly_canonical(hostGameRoot)).string();
        gamePath(logical);search.paths.push_back(entry.path());
    }
    if(error){lastError=error==std::errc::no_such_file_or_directory?3:5;ret(UINT32_MAX,2);return;}
    if(search.paths.empty()){lastError=2;ret(UINT32_MAX,2);return;}
    std::sort(search.paths.begin(),search.paths.end());
    if(!writeFindData(arg(1),search.paths.front())){ret(UINT32_MAX,2);return;}
    search.next=1;uint32_t handle=nextSearchHandle++;fileSearches.emplace(handle,std::move(search));ret(handle,2);
}
void findNextFile(){auto found=fileSearches.find(arg(0));if(found==fileSearches.end()){lastError=6;ret(0,2);return;}
    auto& search=found->second;if(search.next==search.paths.size()){lastError=18;ret(0,2);return;}
    if(!writeFindData(arg(1),search.paths[search.next])){ret(0,2);return;}++search.next;ret(1,2);
}
void findClose(){if(!fileSearches.erase(arg(0))){lastError=6;ret(0,1);return;}ret(1,1);}
void createDirectory(){if(arg(1))throw GuestStop("CreateDirectory security attributes pending");auto path=gamePath(guestString(arg(0)));
    if(::mkdir(path.c_str(),0700)){lastError=errno==EEXIST?183:fileError();ret(0,2);return;}ret(1,2);
}
void fullPathName(){
    auto requested=guestString(arg(0));if(requested.empty()){lastError=123;ret(0,4);return;}
    auto path=gamePath(requested);auto relative=path.lexically_relative(std::filesystem::weakly_canonical(hostGameRoot)).string();
    std::string logical="C:\\blur";if(relative!="."&&!relative.empty())logical+="\\"+relative;
    std::replace(logical.begin(),logical.end(),'/','\\');if(requested.back()=='/'||requested.back()=='\\')logical+='\\';
    uint32_t capacity=arg(1),out=arg(2),part=arg(3);if(capacity<=logical.size()){ret(uint32_t(logical.size()+1),4);return;}
    if(!out||!memory->writable(out,logical.size()+1)||(part&&!memory->writable(part,4))){lastError=87;ret(0,4);return;}
    std::memcpy(ptr(out,logical.size()+1),logical.c_str(),logical.size()+1);
    {static unsigned logged=0;if(++logged<=40)NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","GetFullPathNameA(\"%s\") -> \"%s\"",requested.c_str(),logical.c_str());}
    if(part)write32(part,logical.back()=='\\'?0:out+uint32_t(logical.find_last_of('\\')+1));ret(uint32_t(logical.size()),4);
}
// DeleteFileA / MoveFileA inside the game folder (gamePath refuses anything outside it).
void deleteFile(){
    auto path=gamePath(guestString(arg(0)));
    if(::unlink(path.c_str())){lastError=fileError();ret(0,1);return;}
    lastError=0;ret(1,1);
}
void removeDirectory(){
    auto path=gamePath(guestString(arg(0)));
    if(::rmdir(path.c_str())){lastError=errno==ENOTEMPTY||errno==EEXIST?145:fileError();ret(0,1);return;}  // ERROR_DIR_NOT_EMPTY
    lastError=0;ret(1,1);
}
void moveFile(){
    auto from=gamePath(guestString(arg(0))),to=gamePath(guestString(arg(1)));
    struct stat status{};if(!::stat(to.c_str(),&status)){lastError=183;ret(0,2);return;}  // ERROR_ALREADY_EXISTS
    if(::rename(from.c_str(),to.c_str())){lastError=fileError();ret(0,2);return;}
    lastError=0;ret(1,2);
}
// GetFileTime(handle, creation, access, write): FILETIME is 100 ns ticks since 1601.
void fileTime(){
    auto file=fileHandles.find(arg(0));struct stat status{};
    if(file==fileHandles.end()){lastError=6;ret(0,4);return;}
    if(fstat(file->second,&status)){lastError=fileError();ret(0,4);return;}
    auto ticks=[](const timespec& time){return uint64_t(time.tv_sec)*10000000ull+uint64_t(time.tv_nsec)/100u+116444736000000000ull;};
    uint64_t values[3]={ticks(status.st_mtim),ticks(status.st_atim),ticks(status.st_mtim)};  // no creation time: use the last write
    for(unsigned i=0;i<3;++i)if(arg(1+i))std::memcpy(ptr(arg(1+i),8),&values[i],8);
    lastError=0;ret(1,4);
}
const std::map<std::string,recomp_func_t> fileFunctions={
    {"GetFileTime",fileTime},{"DeleteFileA",deleteFile},{"RemoveDirectoryA",removeDirectory},{"MoveFileA",moveFile},
    {"GetFullPathNameA",fullPathName},{"WriteFile",writeFile},{"FlushFileBuffers",flushFileBuffers},{"SetEndOfFile",setEndOfFile},
    {"FindFirstFileA",findFirstFile},{"FindNextFileA",findNextFile},{"FindClose",findClose},{"CreateDirectoryA",createDirectory},
    {"SetFilePointer",setFilePointer},
    {"GetLogicalDrives",logicalDrives},{"GetDriveTypeA",driveType},
    {"GetLongPathNameA",longPath},{"CreateFileA",createFile},{"ReadFile",readFile},{"GetFileSize",fileSize},{"GetFileAttributesA",fileAttributes}
};
