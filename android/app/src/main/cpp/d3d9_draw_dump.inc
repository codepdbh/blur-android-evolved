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
void before(uint32_t kind,uint32_t method,const uint32_t* args){
    static const bool wanted=testFlag("draw_dump");if(!wanted)return;
    if((kind==2&&method==17)||(kind==13&&method==3))return present();
    if(output&&kind==2&&(method==81||method==82)&&hotDeviceNative)draw(static_cast<IDirect3DDevice9*>(hotDeviceNative),method,args);
}
}
