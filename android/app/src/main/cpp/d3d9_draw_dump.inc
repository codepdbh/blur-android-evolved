// Test flag draw_dump: when files/dump_now exists at a Present, the next frame's
// draws go to files/draws_<n>.bin with what DXVK holds for each (shaders, constants,
// textures, render states), for comparing a frame drawn right with one drawn wrong.
// What the state filter believes is compared with the device at the same time.
namespace drawDump{
constexpr const char* folder="/storage/emulated/0/Android/data/com.androidevolved.blur/files/";
FILE* output=nullptr;unsigned files=0,draws=0,wrong=0;std::unordered_map<const void*,bool> written;
void put(const void* data,size_t size){std::fwrite(data,1,size,output);}
void put32(uint32_t value){put(&value,4);}
template<class Shader>uint32_t shader(Shader* native){
    if(!native)return 0;
    if(!written[native]){written[native]=true;UINT size=0;native->GetFunction(nullptr,&size);std::vector<uint8_t> code(size);native->GetFunction(code.data(),&size);
        put32(0x44414853);put32(uint32_t(uintptr_t(native)));put32(size);put(code.data(),size);}
    native->Release();return uint32_t(uintptr_t(native));
}
// The contents of a vertex buffer and of an uncompressed texture's first level, once per dump.
void contents(IDirect3DVertexBuffer9* buffer){
    if(written[buffer])return;written[buffer]=true;D3DVERTEXBUFFER_DESC desc{};void* data=nullptr;
    if(FAILED(buffer->GetDesc(&desc))||FAILED(buffer->Lock(0,0,&data,D3DLOCK_READONLY|D3DLOCK_NOOVERWRITE)))return;
    put32(0x46465542);put32(uint32_t(uintptr_t(buffer)));put32(desc.Size);put32(desc.Usage);put32(desc.Pool);put(data,desc.Size);buffer->Unlock();
}
void contents(IDirect3DTexture9* texture,const D3DSURFACE_DESC& desc){
    if(written[texture])return;written[texture]=true;D3DLOCKED_RECT rect{};
    if(desc.Pool!=D3DPOOL_MANAGED||(desc.Format!=21&&desc.Format!=22&&desc.Format!=25&&desc.Format!=32)||FAILED(texture->LockRect(0,&rect,nullptr,D3DLOCK_READONLY)))return;
    put32(0x44584554);put32(uint32_t(uintptr_t(texture)));put32(rect.Pitch*desc.Height);put32(desc.Width);put32(desc.Format);put(rect.pBits,rect.Pitch*desc.Height);texture->UnlockRect(0);
}
void mismatch(const char* what,uint32_t index,uint64_t believed,uint32_t actual){
    if(++wrong<=64)NFS_RUNTIME_LOG(ANDROID_LOG_ERROR,"BLUR","State filter: draw %u %s %u believed %08x, device has %08x",draws,what,index,uint32_t(believed),actual);}
// A guest handle the filter holds, as the native object the device should have.
IUnknown* nativeOf(uint64_t handle){auto found=objects.find(uint32_t(handle));return found==objects.end()?nullptr:found->second.native;}
void draw(IDirect3DDevice9* device,uint32_t method,const uint32_t* args){
    IDirect3DVertexShader9* vs=nullptr;IDirect3DPixelShader9* ps=nullptr;device->GetVertexShader(&vs);device->GetPixelShader(&ps);
    auto believes=[&](uint32_t slot,const char* what,uint32_t index,IUnknown* actual){const uint64_t value=stateFilter::known[slot];
        if(value!=stateFilter::unknown&&(value?nativeOf(value):nullptr)!=actual)mismatch(what,index,value,uint32_t(uintptr_t(actual)));};
    believes(stateFilter::vertexShader,"vertex shader",0,vs);believes(stateFilter::pixelShader,"pixel shader",0,ps);
    const uint32_t v=shader(vs),p=shader(ps);
    for(uint32_t i=0;i<4;++i){IDirect3DVertexBuffer9* buffer=nullptr;UINT offset=0,stride=0;device->GetStreamSource(i,&buffer,&offset,&stride);if(buffer){contents(buffer);buffer->Release();}}
    {IDirect3DBaseTexture9* texture=nullptr;D3DSURFACE_DESC desc{};device->GetTexture(0,&texture);
     if(texture){if(texture->GetType()==D3DRTYPE_TEXTURE&&SUCCEEDED(static_cast<IDirect3DTexture9*>(texture)->GetLevelDesc(0,&desc)))contents(static_cast<IDirect3DTexture9*>(texture),desc);texture->Release();}}
    put32(0x57415244);put32(method);for(unsigned i=1;i<7;++i)put32(method==82||i<4?args[i]:0);put32(v);put32(p);
    static float values[2][256][4];device->GetVertexShaderConstantF(0,values[0][0],256);device->GetPixelShaderConstantF(0,values[1][0],224);
    for(unsigned stage=0;stage<2;++stage)for(uint32_t i=0;i<stateFilter::registers[stage];++i){auto& c=stateFilter::constants[stage];
        if(c.known[i]&&std::memcmp(c.values[i],values[stage][i],16))mismatch(stage?"pixel constant":"vertex constant",i,c.values[i][0],floatBits(values[stage][i][0]));}
    put(values[0],256*16);put(values[1],224*16);
    int integers[16][4];BOOL flags[16];
    device->GetVertexShaderConstantI(0,integers[0],16);put(integers,sizeof integers);device->GetVertexShaderConstantB(0,flags,16);put(flags,64);
    device->GetPixelShaderConstantI(0,integers[0],16);put(integers,sizeof integers);device->GetPixelShaderConstantB(0,flags,16);put(flags,64);
    for(uint32_t i=0;i<16;++i){IDirect3DBaseTexture9* texture=nullptr;device->GetTexture(i,&texture);believes(stateFilter::texture+i,"texture",i,texture);
        uint32_t info[4]{uint32_t(uintptr_t(texture))};D3DSURFACE_DESC desc{};
        if(texture&&texture->GetType()==D3DRTYPE_TEXTURE&&SUCCEEDED(static_cast<IDirect3DTexture9*>(texture)->GetLevelDesc(0,&desc))){info[1]=desc.Width;info[2]=desc.Height;info[3]=desc.Format;}
        put(info,16);if(texture)texture->Release();
        for(uint32_t type=1;type<14;++type){DWORD value=0;device->GetSamplerState(i,D3DSAMPLERSTATETYPE(type),&value);const uint64_t known=stateFilter::known[stateFilter::sampler+i*16+type];
            if(known!=stateFilter::unknown&&known!=value)mismatch("sampler state",i*16+type,known,uint32_t(value));}}
    for(uint32_t i=0;i<256;++i){DWORD value=0;if(i>=7&&i<210)device->GetRenderState(D3DRENDERSTATETYPE(i),&value);put32(uint32_t(value));
        const uint64_t known=stateFilter::known[stateFilter::render+i];if(i>=7&&i<210&&known!=stateFilter::unknown&&known!=value)mismatch("render state",i,known,uint32_t(value));}
    IDirect3DSurface9* target=nullptr;device->GetRenderTarget(0,&target);D3DSURFACE_DESC desc{};if(target)target->GetDesc(&desc);
    put32(uint32_t(uintptr_t(target)));put32(desc.Width);put32(desc.Height);put32(desc.Format);if(target)target->Release();
    for(uint32_t i=0;i<4;++i){IDirect3DVertexBuffer9* buffer=nullptr;UINT offset=0,stride=0,frequency=0;device->GetStreamSource(i,&buffer,&offset,&stride);device->GetStreamSourceFreq(i,&frequency);
        believes(stateFilter::stream+i*3,"stream",i,buffer);put32(uint32_t(uintptr_t(buffer)));put32(offset);put32(stride);put32(frequency);if(buffer)buffer->Release();}
    ++draws;
}
void present(){
    if(output){std::fclose(output);output=nullptr;NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","Draw dump %u: %u draws, %u filter mismatches",files,draws,wrong);++files;}
    const std::string trigger=std::string(folder)+"dump_now";
    if(::access(trigger.c_str(),F_OK)||std::remove(trigger.c_str()))return;
    written.clear();draws=wrong=0;output=std::fopen((folder+("draws_"+std::to_string(files)+".bin")).c_str(),"wb");
}
#ifdef BLUR_PGO_GENERATE
// Counting build (NFS_GUEST_PGO=generate): files/pgo_now writes what was counted so far to files/guest.profraw.
extern "C" void __llvm_profile_set_filename(const char* name);extern "C" int __llvm_profile_write_file(void);
void profile(){
    static unsigned frames=0;if(++frames%64)return;const std::string trigger=std::string(folder)+"pgo_now";
    if(::access(trigger.c_str(),F_OK)||std::remove(trigger.c_str()))return;
    static const std::string path=std::string(folder)+"guest.profraw";__llvm_profile_set_filename(path.c_str());
    const int failed=__llvm_profile_write_file();NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","Guest profile written: %d",failed);
}
#endif
void before(uint32_t kind,uint32_t method,const uint32_t* args){
#ifdef BLUR_PGO_GENERATE
    if((kind==2&&method==17)||(kind==13&&method==3))profile();
#endif
    static const bool wanted=testFlag("draw_dump");if(!wanted)return;
    if((kind==2&&method==17)||(kind==13&&method==3))return present();
    if(output&&kind==2&&(method==81||method==82)&&hotDeviceNative)draw(static_cast<IDirect3DDevice9*>(hotDeviceNative),method,args);
}
}
// Test flag first_draws: every draw, clear and upload of the first presents goes to
// files/first_draws.txt as text, with the vertices, constants and viewport of the small
// draws: the Redmi Note 8's GPU hangs in the first frames of the intro movie.
namespace firstDraws{
FILE* output=nullptr;unsigned frame=0;constexpr unsigned frames=400;std::unordered_map<const void*,uint32_t> hashes;
template<class Shader>uint32_t hash(Shader* native){
    if(!native)return 0;
    auto [entry,added]=hashes.try_emplace(native,2166136261u);
    if(added){UINT size=0;native->GetFunction(nullptr,&size);std::vector<uint8_t> code(size);native->GetFunction(code.data(),&size);for(uint8_t byte:code)entry->second=(entry->second^byte)*16777619u;}
    const uint32_t value=entry->second;native->Release();return value;
}
void surface(const char* name,IDirect3DSurface9* native){
    D3DSURFACE_DESC desc{};if(native){native->GetDesc(&desc);native->Release();}
    std::fprintf(output," %s=%08x:%ux%u:%u",name,uint32_t(uintptr_t(native)),desc.Width,desc.Height,unsigned(desc.Format));
}
void floats(const void* data,size_t count){
    for(size_t i=0;i<count;++i){uint32_t bits;std::memcpy(&bits,static_cast<const uint8_t*>(data)+i*4,4);float value;std::memcpy(&value,&bits,4);std::fprintf(output," %g/%08x",double(value),bits);}
}
void draw(IDirect3DDevice9* device,uint32_t method,const uint32_t* args){
    IDirect3DVertexShader9* vs=nullptr;IDirect3DPixelShader9* ps=nullptr;device->GetVertexShader(&vs);device->GetPixelShader(&ps);
    const uint32_t v=hash(vs),p=hash(ps);
    const uint32_t type=args[1],primitives=method==81?args[3]:method==82?args[6]:method==83?args[2]:args[4];
    std::fprintf(output,"f%u draw%u type=%u prims=%u vs=%08x ps=%08x",frame,method,type,primitives,v,p);
    D3DVIEWPORT9 view{};device->GetViewport(&view);std::fprintf(output," view=%u,%u,%ux%u,%g-%g",unsigned(view.X),unsigned(view.Y),unsigned(view.Width),unsigned(view.Height),double(view.MinZ),double(view.MaxZ));
    RECT clip{};device->GetScissorRect(&clip);std::fprintf(output," clip=%d,%d,%d,%d",int(clip.left),int(clip.top),int(clip.right),int(clip.bottom));
    IDirect3DSurface9* target=nullptr;device->GetRenderTarget(0,&target);surface("rt",target);target=nullptr;device->GetDepthStencilSurface(&target);surface("ds",target);
    std::fputs(" rs",output);for(uint32_t state:{7u,14u,15u,19u,20u,22u,23u,27u,52u,168u,174u,175u,195u}){DWORD value=0;device->GetRenderState(D3DRENDERSTATETYPE(state),&value);std::fprintf(output," %u:%x",state,unsigned(value));}
    for(uint32_t i=0;i<4;++i){IDirect3DBaseTexture9* texture=nullptr;device->GetTexture(i,&texture);if(!texture)continue;D3DSURFACE_DESC desc{};
        if(texture->GetType()==D3DRTYPE_TEXTURE)static_cast<IDirect3DTexture9*>(texture)->GetLevelDesc(0,&desc);
        std::fprintf(output," t%u=%08x:%ux%u:%u",i,uint32_t(uintptr_t(texture)),desc.Width,desc.Height,unsigned(desc.Format));texture->Release();}
    if(primitives<=4){
        static float values[16][4];device->GetVertexShaderConstantF(0,values[0],16);std::fputs("\n  c",output);floats(values,64);
        const uint32_t count=type==4?primitives*3:primitives+2;
        IDirect3DVertexDeclaration9* declaration=nullptr;device->GetVertexDeclaration(&declaration);
        if(declaration){D3DVERTEXELEMENT9 elements[65];UINT size=0;declaration->GetDeclaration(nullptr,&size);if(size<=65&&SUCCEEDED(declaration->GetDeclaration(elements,&size))){std::fputs("\n  decl",output);
            for(UINT i=0;i<size&&elements[i].Stream!=0xff;++i)std::fprintf(output," s%u+%u:t%u:u%u.%u",unsigned(elements[i].Stream),unsigned(elements[i].Offset),unsigned(elements[i].Type),unsigned(elements[i].Usage),unsigned(elements[i].UsageIndex));}declaration->Release();}
        if(method==83){std::fprintf(output,"\n  up stride=%u",args[4]);floats(pointer(args[3]),count*args[4]/4);}
        else if(method==81||method==82)for(uint32_t i=0;i<3;++i){IDirect3DVertexBuffer9* buffer=nullptr;UINT offset=0,stride=0;device->GetStreamSource(i,&buffer,&offset,&stride);if(!buffer)continue;
            D3DVERTEXBUFFER_DESC desc{};void* data=nullptr;buffer->GetDesc(&desc);const uint32_t first=offset+(method==81?args[2]:args[2]+args[3])*stride;
            std::fprintf(output,"\n  stream%u=%08x size=%u usage=%x pool=%u first=%u stride=%u",i,uint32_t(uintptr_t(buffer)),desc.Size,unsigned(desc.Usage),unsigned(desc.Pool),first,stride);
            if(first+count*stride<=desc.Size&&SUCCEEDED(buffer->Lock(0,0,&data,D3DLOCK_READONLY|D3DLOCK_NOOVERWRITE))){floats(static_cast<uint8_t*>(data)+first,count*stride/4);buffer->Unlock();}
            buffer->Release();}
    }
    std::fputc('\n',output);
}
void before(uint32_t kind,uint32_t method,const uint32_t* args){
    static const bool wanted=testFlag("first_draws");if(!wanted||frame>=frames)return;
    if(!output){output=std::fopen("/storage/emulated/0/Android/data/com.androidevolved.blur/files/first_draws.txt","w");if(!output){frame=frames;return;}}
    if((kind==2&&method==17)||(kind==13&&method==3)){std::fprintf(output,"f%u present\n",frame);std::fflush(output);if(++frame==frames){std::fclose(output);output=nullptr;}return;}
    if(kind!=2||!hotDeviceNative)return;
    if(method>=81&&method<=84)draw(static_cast<IDirect3DDevice9*>(hotDeviceNative),method,args);
    else if(method==43)std::fprintf(output,"f%u clear rects=%u flags=%x color=%08x z=%08x stencil=%u\n",frame,args[1],args[3],args[4],args[5],args[6]);
    else if(method==31||method==34)std::fprintf(output,"f%u method%u %08x %08x %08x %08x\n",frame,method,args[1],args[2],args[3],args[4]);
}
}
// The movies' full screen quad is drawn without the depth buffer, which the game has just
// cleared, so the picture is the same: that quad is the draw an Adreno 610 does not finish
// when it hangs at the start of the intro. The states go back after the draw. Test flags:
// movie_depth leaves the quad as the game draws it, movie_opaque also takes away its alpha
// test, blending and colour mask.
struct PlainMovie{
    IDirect3DDevice9* device=nullptr;IDirect3DSurface9* depth=nullptr;std::vector<std::pair<D3DRENDERSTATETYPE,DWORD>> states;bool unbound=false;
    void set(D3DRENDERSTATETYPE state,DWORD value){DWORD before=0;device->GetRenderState(state,&before);states.emplace_back(state,before);device->SetRenderState(state,value);}
    PlainMovie(IDirect3DDevice9* native,const uint32_t* args){
        static const bool noDepth=!testFlag("movie_depth"),opaque=testFlag("movie_opaque");
        if((!noDepth&&!opaque)||args[1]!=D3DPT_TRIANGLESTRIP||args[3]!=2)return;
        IDirect3DBaseTexture9* texture=nullptr;D3DSURFACE_DESC desc{};native->GetTexture(0,&texture);if(!texture)return;
        if(texture->GetType()==D3DRTYPE_TEXTURE)static_cast<IDirect3DTexture9*>(texture)->GetLevelDesc(0,&desc);texture->Release();
        if(desc.Width!=1280||desc.Height!=720||!(desc.Usage&D3DUSAGE_RENDERTARGET))return;
        device=native;static unsigned count=0;if(count++<3)NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","Movie quad drawn plain: depth %s, %s",noDepth?"off":"as is",opaque?"opaque":"as is");
        if(noDepth){set(D3DRS_ZENABLE,FALSE);set(D3DRS_ZWRITEENABLE,FALSE);device->GetDepthStencilSurface(&depth);device->SetDepthStencilSurface(nullptr);unbound=true;}
        if(opaque){set(D3DRS_ALPHATESTENABLE,FALSE);set(D3DRS_ALPHABLENDENABLE,FALSE);set(D3DRS_COLORWRITEENABLE,15);}
    }
    ~PlainMovie(){if(!device)return;if(unbound){device->SetDepthStencilSurface(depth);if(depth)depth->Release();}
        for(auto state=states.rbegin();state!=states.rend();++state)device->SetRenderState(state->first,state->second);}
};
