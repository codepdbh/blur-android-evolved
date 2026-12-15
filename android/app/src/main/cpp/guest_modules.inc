// Game DLLs that run as lifted code next to Speed.exe. server.dll is EA's LAN
// game server: hosting a LAN race does LoadLibrary("server.dll") and calls its
// StartServer/StopServer/IsServerRunning exports.
//
// Lifted code bakes absolute addresses, so each DLL is lifted (run_lift.py
// --prefix) from a copy relocated to a fixed guest base (prepare_module.py) and
// mapped here at that same base: the original file from the game folder, with
// its base relocations applied for that base. The layout check below ties the
// file to the generated code.
struct GuestModuleSpec {const char* name;uint32_t base,preferredBase,imageSize;bool lifted;};
constexpr GuestModuleSpec guestModuleSpecs[]={
    // Blur.exe spans 0x00400000..0x020CE000; modules follow it, below the first
    // 64-bit heap arena (0x10000000). Each is the player's own file, relocated
    // at load time to the base its generated code was lifted for.
    // d3dx9_42.dll (DirectX June 2010, from Windows/SysWOW64): math, texture
    // loaders and D3DXCompileShader.
    {"d3dx9_42.dll",0x02200000u,0x10000000u,0x1e5000u,true},
    // binkw32.dll (game folder): intro and tutorial movies.
    {"binkw32.dll",0x02400000u,0x18000000u,0x3a000u,true},
    // msvcr90.dll (VC++ 2008 CRT, Windows/WinSxS): Blur imports 204 CRT
    // functions; running the real CRT keeps its exact semantics.
    {"msvcr90.dll",0x02700000u,0x78520000u,0xa3000u,true},
    // D3DCompiler_42.dll (DirectX June 2010, Windows/SysWOW64): the HLSL
    // compiler D3DXCompileShader loads. Blur compiles its movie (YUV->RGB)
    // pixel shaders with it at run time; without it movies show luma only.
    {"d3dcompiler_42.dll",0x02500000u,0x10000000u,0x1e7000u,true},
};
bool isLiftedModuleName(const std::string& dll){for(auto& s:guestModuleSpecs)if(dll==s.name)return s.lifted;return false;}
struct GuestModule {
    const GuestModuleSpec* spec;uint32_t entry=0,references=0;
    std::map<std::string,uint32_t> exports;  // name or "#ordinal" -> VA
};
std::map<uint32_t,GuestModule> guestModules;  // by base (the HMODULE)

GuestModule* findGuestModule(uint32_t handle){auto found=guestModules.find(handle);return found==guestModules.end()?nullptr:&found->second;}
GuestModule* findGuestModule(const std::string& name){
    for(auto& [base,module]:guestModules)if(module.spec->name==name)return &module;
    return nullptr;
}
bool isGuestModule(uint32_t handle){return findGuestModule(handle)!=nullptr;}
const char* guestModuleName(uint32_t handle){auto* m=findGuestModule(handle);return m?m->spec->name:nullptr;}
uint32_t guestModuleHandle(const std::string& name){auto* module=findGuestModule(name);return module?module->spec->base:0;}
bool guestModuleExport(uint32_t handle,const std::string& name,uint32_t& va){
    auto* module=findGuestModule(handle);if(!module)return false;
    auto found=module->exports.find(name);if(found==module->exports.end())return false;
    va=found->second;return true;
}
void applyRelocations(uint32_t base,uint32_t size,uint32_t rva,uint32_t bytes,int64_t delta){
    moduleRange(size,rva,bytes);
    for(uint32_t offset=0;offset+8<=bytes;){
        uint32_t page=read32(base+rva+offset),blockSize=read32(base+rva+offset+4);
        if(blockSize<8||offset+blockSize>bytes)throw GuestStop("Bad base relocation block");
        for(uint32_t entry=8;entry+2<=blockSize;entry+=2){
            uint16_t value;std::memcpy(&value,ptr(base+rva+offset+entry,2),2);
            uint32_t type=value>>12,target=page+(value&0xfff);
            if(type==0)continue;  // IMAGE_REL_BASED_ABSOLUTE padding
            if(type!=3)throw GuestStop("Unsupported base relocation type "+std::to_string(type));
            moduleRange(size,target,4);write32(base+target,uint32_t(int64_t(read32(base+target))+delta));
        }
        offset+=blockSize;
    }
}
// Maps, relocates and binds the DLL, then runs DllMain(PROCESS_ATTACH). Returns the HMODULE or 0.
uint32_t loadGuestModule(const std::string& name){
    if(auto* loaded=findGuestModule(name)){++loaded->references;return loaded->spec->base;}
    const GuestModuleSpec* spec=nullptr;
    for(auto& candidate:guestModuleSpecs)if(name==candidate.name)spec=&candidate;
    if(!spec)return 0;
    if(!spec->lifted){NFS_RUNTIME_LOG(ANDROID_LOG_WARN,"BLUR","%s: this build has no lifted code for it",name.c_str());return 0;}
    std::ifstream stream(gamePath(std::string("C:\\blur\\")+name),std::ios::binary);
    if(!stream){NFS_RUNTIME_LOG(ANDROID_LOG_WARN,"BLUR","%s is missing from the game folder",name.c_str());return 0;}
    std::vector<unsigned char> file((std::istreambuf_iterator<char>(stream)),{});
    auto dos=fileStruct<pe_dos_header>(file,0);
    if(dos.e_magic!=0x5a4d||dos.e_lfanew<0)throw GuestStop(name+": invalid DOS header");
    auto nt=fileStruct<pe_nt_headers32>(file,dos.e_lfanew);auto opt=nt.OptionalHeader;
    if(nt.Signature!=0x4550||nt.FileHeader.Machine!=0x14c||opt.Magic!=0x10b||!(nt.FileHeader.Characteristics&0x2000))
        throw GuestStop(name+": expected an x86 PE32 DLL");
    uint32_t base=spec->base,size=opt.SizeOfImage,entry=base+opt.AddressOfEntryPoint;
    if(opt.ImageBase!=spec->preferredBase||size!=spec->imageSize||!recomp_lookup(entry)){
        // Another build of the DLL than the one the code was lifted from (same base and
        // size, different code): it cannot run. LoadLibrary fails as for a missing file,
        // which the game survives (no LAN hosting), instead of stopping the whole game.
        uint32_t sum=0;for(unsigned char byte:file)sum=sum*31+byte;
        NFS_RUNTIME_LOG(ANDROID_LOG_ERROR,"BLUR","%s: not the build the code was lifted from (base %s, size %s, entry %s, timestamp %08x, %zu bytes, sum %08x); LoadLibrary fails",
            name.c_str(),hex(opt.ImageBase).c_str(),hex(size).c_str(),hex(opt.AddressOfEntryPoint).c_str(),nt.FileHeader.TimeDateStamp,file.size(),sum);
        if(name=="server.dll")postGuestNotice("server.dll");
        return 0;
    }
    memory->commit(base,size);
    std::memset(ptr(base,size),0,size);
    if(opt.SizeOfHeaders>file.size()||opt.SizeOfHeaders>size)throw GuestStop(name+": truncated PE headers");
    std::memcpy(ptr(base,opt.SizeOfHeaders),file.data(),opt.SizeOfHeaders);
    uint64_t sections=uint64_t(dos.e_lfanew)+24+nt.FileHeader.SizeOfOptionalHeader;
    for(uint32_t i=0;i<nt.FileHeader.NumberOfSections;++i){
        auto section=fileStruct<pe_section_header>(file,sections+i*sizeof(pe_section_header));
        moduleRange(size,section.VirtualAddress,std::max(section.VirtualSize,section.SizeOfRawData));
        if(uint64_t(section.PointerToRawData)+section.SizeOfRawData>file.size())throw GuestStop(name+": truncated PE section");
        std::memcpy(ptr(base+section.VirtualAddress,section.SizeOfRawData),file.data()+section.PointerToRawData,section.SizeOfRawData);
    }
    auto relocations=opt.DataDirectory[PE_DIR_BASERELOC];
    if(!relocations.Size)throw GuestStop(name+": no base relocations to move it to "+hex(base));
    applyRelocations(base,size,relocations.VirtualAddress,relocations.Size,int64_t(base)-int64_t(opt.ImageBase));
    size_t deferredBefore=deferredModuleImports.size();
    bindImports(base,size,opt.DataDirectory[PE_DIR_IMPORT].VirtualAddress,opt.DataDirectory[PE_DIR_IMPORT].Size);
    // This module's own imports of other lifted DLLs (d3dx9_42 -> msvcr90):
    // those DLLs load and bind first, so DllMain never calls an empty slot
    // (d3dx9_42's CRT startup called a null malloc). The entries are taken
    // out of the shared list, which the caller may be walking.
    std::vector<DeferredModuleImport> own(deferredModuleImports.begin()+deferredBefore,deferredModuleImports.end());
    deferredModuleImports.resize(deferredBefore);
    for(auto& item:own){
        uint32_t handle=loadGuestModule(item.dll),va=0;
        if(!handle)throw GuestStop(name+" needs "+item.dll+": copy it into the blur folder");
        if(!guestModuleExport(handle,item.name,va))throw GuestStop(item.dll+" has no export "+item.name+" (imported by "+name+")");
        write32(item.slot,va);
    }
    GuestModule module{spec,entry,1,{}};
    auto exports=opt.DataDirectory[0];
    if(exports.Size){
        moduleRange(size,exports.VirtualAddress,40);uint32_t directory=base+exports.VirtualAddress;
        uint32_t ordinalBase=read32(directory+16),functions=read32(directory+20),names=read32(directory+24);
        uint32_t addressTable=read32(directory+28),nameTable=read32(directory+32),ordinalTable=read32(directory+36);
        moduleRange(size,addressTable,uint64_t(functions)*4);moduleRange(size,nameTable,uint64_t(names)*4);moduleRange(size,ordinalTable,uint64_t(names)*2);
        for(uint32_t i=0;i<functions;++i)if(uint32_t rva=read32(base+addressTable+i*4))module.exports["#"+std::to_string(ordinalBase+i)]=base+rva;
        for(uint32_t i=0;i<names;++i){
            uint16_t index;std::memcpy(&index,ptr(base+ordinalTable+i*2,2),2);
            if(index<functions)module.exports[moduleString(base,size,read32(base+nameTable+i*4))]=base+read32(base+addressTable+index*4u);
        }
    }
    guestModules[base]=module;
    NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","%s mapped at %08x (preferred %08x), %zu exports; running DllMain",name.c_str(),base,opt.ImageBase,module.exports.size());
    if(!callGuest(entry,{base,1,0})){  // DLL_PROCESS_ATTACH
        guestModules.erase(base);
        NFS_RUNTIME_LOG(ANDROID_LOG_WARN,"BLUR","%s: DllMain refused PROCESS_ATTACH",name.c_str());
        return 0;
    }
    return base;
}
// FreeLibrary: the last reference runs DllMain(PROCESS_DETACH); the next load maps a fresh copy.
bool freeGuestModule(uint32_t handle){
    auto* module=findGuestModule(handle);if(!module)return false;
    if(--module->references)return true;
    uint32_t entry=module->entry;
    callGuest(entry,{handle,0,0});  // DLL_PROCESS_DETACH
    NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","%s unloaded",module->spec->name);
    guestModules.erase(handle);
    return true;
}

// speed.exe's imports of lifted DLLs, recorded by bindImports: map each DLL
// (DllMain runs here, on the prepared guest machine) and store the export VAs.
// Diagnostic wrapper (BLUR_SHADER_TRACE in the boot log): the shader bytecode
// Blur hands to D3DXGetShaderConstantTable, as size + FNV-1a hash, then the
// lifted export. Compared against the Windows host's log of the same calls.
uint32_t liftedGetShaderConstantTable=0;
static uint32_t shaderTokens(uint32_t code){
    for(uint32_t i=1;i<65536;){uint32_t t=read32(code+i*4);
        if(t==0x0000ffffu)return i+1;
        if((t&0xffff)==0xfffeu){i+=1+(t>>16);continue;}   // comment block
        ++i;}
    return 0;
}
void traceGetShaderConstantTable(){
    uint32_t code=arg(0),table=arg(1);static unsigned count=0;
    uint32_t tokens=code?shaderTokens(code):0;uint32_t h=2166136261u;
    for(uint32_t i=0;i<tokens*4;++i)h=(h^*static_cast<uint8_t*>(ptr(code+i,1)))*16777619u;
    uint32_t r=callGuest(liftedGetShaderConstantTable,{code,table});
    if(++count<=40)NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","SHADER #%u ver %08x tokens %u fnv %08x -> %08x table %08x",count,code?read32(code):0,tokens,h,r,table?read32(table):0);
    ret(r,2);
}
// D3DXCompileShader: Blur compiles its Bink YUV->RGB pixel shaders at run
// time; a failure leaves a null shader and the movies draw from luma alone.
// Logs the result and the compiler's messages.
uint32_t liftedCompileShader=0;
void traceCompileShader(){
    std::vector<uint32_t> args;for(uint32_t i=0;i<10;++i)args.push_back(arg(i));
    static uint32_t scratch=0;if(!scratch)scratch=allocate(4);
    uint32_t errors=args[8]?args[8]:scratch;write32(errors,0);args[8]=errors;
    uint32_t r=callGuest(liftedCompileShader,args);
    std::string message;uint32_t buffer=read32(errors);
    if(buffer){uint32_t vtable=read32(buffer);uint32_t text=callGuest(read32(vtable+12),{buffer}),size=callGuest(read32(vtable+16),{buffer});
        if(text&&size)message.assign(static_cast<const char*>(ptr(text,size)),std::min<uint32_t>(size,600));}
    static unsigned count=0;
    if(++count<=40||int32_t(r)<0)NFS_RUNTIME_LOG(int32_t(r)<0?ANDROID_LOG_ERROR:ANDROID_LOG_INFO,"BLUR","D3DXCompileShader #%u %s %s len=%u -> %08x shader=%08x %s",count,
        args[4]?guestString(args[4]).c_str():"",args[5]?guestString(args[5]).c_str():"",args[1],r,args[7]?read32(args[7]):0,message.c_str());
    if(buffer&&!arg(8))callGuest(read32(read32(buffer)+8),{buffer});   // ours: release it
    ret(r,10);
}
// Diagnostic forwarder for Blur's imports from the lifted binkw32: logs the
// arguments and result of each export (the first calls, then every 200th up to 4000, then every 200000th) and
// runs the lifted export. One entry serves all of them: the import slot being
// called (h_import) names the target; stdcall "_Name@N" gives the argument count.
std::map<uint32_t,std::pair<uint32_t,std::string>> tracedImports;   // import index -> lifted VA, name
void traceForward(){
    uint32_t index=(recomp_cpu->h_import-importBase)/16;auto found=tracedImports.find(index);
    if(found==tracedImports.end())throw GuestStop("trace forward without target");
    const auto& [target,name]=found->second;
    auto at=name.rfind('@');uint32_t argc=at==std::string::npos?0:uint32_t(std::stoul(name.substr(at+1)))/4;
    std::vector<uint32_t> args;for(uint32_t i=0;i<argc;++i)args.push_back(arg(i));
    uint32_t result=callGuest(target,args);
    static std::map<std::string,unsigned> calls;unsigned n=++calls[name];
    if(n<=6||(n<=4000&&n%200==0)||n%200000==0){
        std::string text;for(uint32_t v:args)text+=" "+hex(v);
        NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","BINK %s #%u (%s ) -> %08x",name.c_str(),n,text.c_str(),result);
    }
    ret(result,argc);
}
void bindDeferredModuleImports(){
    for(size_t i=0;i<deferredModuleImports.size();++i){
        auto item=deferredModuleImports[i];   // loading may append to the list
        uint32_t handle=loadGuestModule(item.dll),va=0;
        if(!handle)throw GuestStop(item.dll+" is required: copy it into the blur folder (DirectX runtime, from Windows/SysWOW64)");
        if(!guestModuleExport(handle,item.name,va))throw GuestStop(item.dll+" has no export "+item.name);
        // Blur's movie audio mixer looks the track up (BinkGetTrackID) for every
        // sample, ~90k calls a second: those bind straight to the lifted export.
        if(item.dll=="binkw32.dll"&&item.name!="_BinkGetTrackID@8"){
            uint32_t index=uint32_t(imports.size());tracedImports[index]={va,item.name};
            va=importBase+index*16;imports.push_back({"binkw32.dll!"+item.name+" (trace)",traceForward});
        }
        if(item.dll=="d3dx9_42.dll"&&item.name=="D3DXCompileShader"){
            liftedCompileShader=va;va=importBase+uint32_t(imports.size())*16;
            imports.push_back({"d3dx9_42.dll!D3DXCompileShader (trace)",traceCompileShader});
        }
        if(item.dll=="d3dx9_42.dll"&&item.name=="D3DXGetShaderConstantTable"){
            liftedGetShaderConstantTable=va;va=importBase+uint32_t(imports.size())*16;
            imports.push_back({"d3dx9_42.dll!D3DXGetShaderConstantTable (trace)",traceGetShaderConstantTable});
        }
        write32(item.slot,va);
    }
    if(!deferredModuleImports.empty())NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","Bound %zu imports to lifted DLLs",deferredModuleImports.size());
}
