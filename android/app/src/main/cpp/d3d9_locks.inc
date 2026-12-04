struct ResourceLock {void* native;uint32_t guest,size,pitch,rowBytes,rows,flags;CompressedView compressed{};RECT rectangle{};uint32_t nativePitch{};bool mirrored=false;};
std::map<uint64_t,ResourceLock> resourceLocks;
std::set<uint64_t> planeLocks;   // single-channel texture levels (movie planes), for the unlock log
uint64_t lockKey(uint32_t object,uint32_t subresource){return (uint64_t(object)<<32)|subresource;}
uint32_t rowBytes(D3DFORMAT format,uint32_t width){
    switch(format){
    case D3DFMT_DXT1:return ((width+3)/4)*8;
    case D3DFMT_DXT2:case D3DFMT_DXT3:case D3DFMT_DXT4:case D3DFMT_DXT5:return ((width+3)/4)*16;
    case D3DFMT_R8G8B8:return width*3;
    case D3DFMT_A8:case D3DFMT_L8:case D3DFMT_P8:return width;
    case D3DFMT_R5G6B5:case D3DFMT_X1R5G5B5:case D3DFMT_A1R5G5B5:case D3DFMT_A4R4G4B4:
    case D3DFMT_X4R4G4B4:case D3DFMT_A8L8:case D3DFMT_L16:case D3DFMT_R16F:case D3DFMT_V8U8:return width*2;
    case D3DFMT_A8R8G8B8:case D3DFMT_X8R8G8B8:case D3DFMT_A8B8G8R8:case D3DFMT_X8B8G8R8:
    case D3DFMT_A2R10G10B10:case D3DFMT_A2B10G10R10:case D3DFMT_G16R16:case D3DFMT_R32F:
    case D3DFMT_G16R16F:case D3DFMT_Q8W8V8U8:case D3DFMT_V16U16:return width*4;
    case D3DFMT_A16B16G16R16:case D3DFMT_A16B16G16R16F:case D3DFMT_G32R32F:return width*8;
    case D3DFMT_A32B32G32R32F:return width*16;
    default:throw std::runtime_error("D3D9 lock pixel format pending: "+std::to_string(format));
    }
}
bool blockCompressed(D3DFORMAT format){return format>=D3DFMT_DXT1&&format<=D3DFMT_DXT5;}
HRESULT lockPixels(uint32_t address,uint32_t subresource,const D3DSURFACE_DESC& desc,
                   const D3DLOCKED_RECT& native,const RECT* rect,uint32_t flags,uint32_t output){
    uint32_t width=rect?rect->right-rect->left:desc.Width,height=rect?rect->bottom-rect->top:desc.Height;
    auto view=compressionView(address);
    if(view.texture){
        if(subresource){view.level=subresource%32;view.face=subresource/32;}
        auto& texture=*view.texture;uint32_t fullWidth=texture.mipWidth(view.level),fullHeight=texture.mipHeight(view.level);
        RECT region=rect?*rect:RECT{0,0,static_cast<LONG>(fullWidth),static_cast<LONG>(fullHeight)};
        if(region.left<0||region.top<0||region.right>static_cast<LONG>(fullWidth)||region.bottom>static_cast<LONG>(fullHeight)||region.right<=region.left||region.bottom<=region.top)
            throw std::runtime_error("Invalid compressed lock rectangle");
        if((region.left%4)||(region.top%4)||(region.right%4&&region.right!=static_cast<LONG>(fullWidth))||(region.bottom%4&&region.bottom!=static_cast<LONG>(fullHeight)))
            throw std::runtime_error("Compressed lock rectangle must follow block boundaries");
        if(native.Pitch<=0||static_cast<uint32_t>(native.Pitch)<static_cast<uint32_t>(region.right-region.left)*(texture.mode()==1?2:4))throw std::runtime_error("Invalid decoded texture pitch");
        uint32_t pitch=texture.pitch(view.level),rows=(region.bottom-region.top+3)/4,bytes=((region.right-region.left+3)/4)*texture.blockBytes();
        uint32_t temporary=allocateGuest(pitch*rows),offset=(region.top/4)*pitch+(region.left/4)*texture.blockBytes();auto& raw=texture.bytes(view.face,view.level);
        if(!(flags&D3DLOCK_DISCARD))for(uint32_t row=0;row<rows;++row)std::memcpy(static_cast<uint8_t*>(pointer(temporary))+row*pitch,raw.data()+offset+row*pitch,bytes);
        resourceLocks.emplace(lockKey(address,subresource),ResourceLock{native.pBits,temporary,pitch*rows,pitch,bytes,rows,flags,view,region,static_cast<uint32_t>(native.Pitch)});
        write(output,pitch);write(output+4,temporary);return D3D_OK;
    }
    uint32_t rows=blockCompressed(desc.Format)?(height+3)/4:height,bytes=rowBytes(desc.Format,width);
    if(native.Pitch<=0||static_cast<uint32_t>(native.Pitch)<bytes||!rows)throw std::runtime_error("Invalid D3D9 lock pitch");
    uint64_t size=uint64_t(native.Pitch)*rows;if(size>0x7fffffff)throw std::runtime_error("D3D9 lock allocation too large");
    uint32_t temporary=allocateGuest(size);
    if(!(flags&D3DLOCK_DISCARD))for(uint32_t row=0;row<rows;++row)std::memcpy(static_cast<uint8_t*>(pointer(temporary))+row*native.Pitch,static_cast<const uint8_t*>(native.pBits)+row*native.Pitch,bytes);
    resourceLocks.emplace(lockKey(address,subresource),ResourceLock{native.pBits,temporary,static_cast<uint32_t>(size),static_cast<uint32_t>(native.Pitch),bytes,rows,flags});
    write(output,native.Pitch);write(output+4,temporary);return D3D_OK;
}
void copyLockBack(uint32_t address,uint32_t subresource){
    auto lock=resourceLocks.find(lockKey(address,subresource));if(lock==resourceLocks.end())throw std::runtime_error("D3D9 unlock without guest lock");
    auto& data=lock->second;
    {static unsigned logged=0;if(planeLocks.count(lockKey(address,subresource))&&logged<60){static std::map<uint64_t,uint32_t> lastHash;
        // first bytes of each row of single-channel locks: does Bink write anything?
        uint32_t h=2166136261u,nonzero=0;const uint8_t* g=static_cast<const uint8_t*>(pointer(data.guest));
        for(uint32_t r=0;r<data.rows;++r)for(uint32_t i=0;i<data.rowBytes;++i){uint8_t b=g[r*data.pitch+i];h=(h^b)*16777619u;nonzero+=b!=0;}
        auto& previous=lastHash[lockKey(address,subresource)];if(previous!=h){previous=h;++logged;NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","Unlock %08x sub=%u %ux%u fnv=%08x nonzero=%u flags=%x",address,subresource,data.rowBytes,data.rows,h,nonzero,data.flags);}}}if(!(data.flags&D3DLOCK_READONLY))for(uint32_t row=0;row<data.rows;++row)
        if(!data.compressed.texture)std::memcpy(static_cast<uint8_t*>(data.native)+row*data.pitch,static_cast<const uint8_t*>(pointer(data.guest))+row*data.pitch,data.rowBytes);
    if(data.compressed.texture&&!(data.flags&D3DLOCK_READONLY)){
        auto& texture=*data.compressed.texture;auto& raw=texture.bytes(data.compressed.face,data.compressed.level);
        uint32_t offset=(data.rectangle.top/4)*data.pitch+(data.rectangle.left/4)*texture.blockBytes();
        for(uint32_t row=0;row<data.rows;++row)std::memcpy(raw.data()+offset+row*data.pitch,static_cast<const uint8_t*>(pointer(data.guest))+row*data.pitch,data.rowBytes);
        uint32_t width=texture.mipWidth(data.compressed.level),height=texture.mipHeight(data.compressed.level);
        if(texture.mode()==1)decodeDXT1Rect16(width,height,raw.data(),raw.size(),uint32_t(data.rectangle.left),uint32_t(data.rectangle.top),
                      uint32_t(data.rectangle.right),uint32_t(data.rectangle.bottom),static_cast<uint8_t*>(data.native),data.nativePitch);
        else decodeDXTRect(texture.mode(),width,height,raw.data(),raw.size(),uint32_t(data.rectangle.left),uint32_t(data.rectangle.top),
                      uint32_t(data.rectangle.right),uint32_t(data.rectangle.bottom),static_cast<uint8_t*>(data.native),data.nativePitch);
    }
}
void releaseLock(uint32_t address,uint32_t subresource){auto lock=resourceLocks.find(lockKey(address,subresource));if(lock!=resourceLocks.end()){if(!lock->second.mirrored)freeGuest(lock->second.guest);resourceLocks.erase(lock);}}
// System-memory texture levels keep one guest copy for their lifetime, so a
// pointer from LockRect stays valid after UnlockRect, as it does on Windows.
// Blur locks its movie planes, hands the pointers to BinkRegisterFrameBuffers,
// unlocks, and Bink decodes into them later; the copy reaches the native
// texture at every unlock and again before UpdateTexture reads it.
// stale: the GPU wrote the native level since (GetRenderTargetData: Blur reads
// its scene luminance back this way); the next lock refreshes the copy.
struct TextureMirror {uint32_t guest,pitch,rowBytes,rows;bool stale=true;};
std::map<uint64_t,TextureMirror> textureMirrors;
void dropTextureMirrors(uint32_t address){   // 0: all of them
    for(auto it=textureMirrors.begin();it!=textureMirrors.end();){
        if(address&&uint32_t(it->first>>32)!=address){++it;continue;}
        freeGuest(it->second.guest);it=textureMirrors.erase(it);
    }
}
void staleTextureMirrors(uint32_t surface){   // a surface the GPU just wrote
    auto found=objects.find(surface);if(found==objects.end()||!found->second.parent)return;
    uint32_t texture=found->second.parent;
    for(auto it=textureMirrors.lower_bound(lockKey(texture,0));it!=textureMirrors.end()&&uint32_t(it->first>>32)==texture;++it)it->second.stale=true;
}
void syncTextureMirrors(uint32_t address){
    auto it=textureMirrors.lower_bound(lockKey(address,0));
    if(it==textureMirrors.end()||uint32_t(it->first>>32)!=address)return;
    auto texture=nativeObject<IDirect3DTexture9>(address);
    for(;it!=textureMirrors.end()&&uint32_t(it->first>>32)==address;++it){
        uint32_t level=uint32_t(it->first);if(resourceLocks.count(it->first)||it->second.stale)continue;   // stale: the native level is newer
        D3DLOCKED_RECT native{};if(FAILED(texture->LockRect(level,&native,nullptr,0)))continue;
        const auto& mirror=it->second;
        {static unsigned calls=0;if(planeLocks.count(it->first)&&(++calls<=48||calls%600==0)){
            const uint8_t* g=static_cast<const uint8_t*>(pointer(mirror.guest));int lo=255,hi=0;
            for(uint32_t row=0;row<mirror.rows;row+=7)for(uint32_t i=0;i<mirror.rowBytes;i+=5){int v=g[size_t(row)*mirror.pitch+i];lo=v<lo?v:lo;hi=v>hi?v:hi;}
            NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","Plane sync #%u tex=%08x %ux%u range %d..%d guest=%08x",calls,address,mirror.rowBytes,mirror.rows,lo,hi,mirror.guest);}}
        for(uint32_t row=0;row<mirror.rows;++row)
            std::memcpy(static_cast<uint8_t*>(native.pBits)+size_t(row)*native.Pitch,static_cast<const uint8_t*>(pointer(mirror.guest))+size_t(row)*mirror.pitch,mirror.rowBytes);
        texture->UnlockRect(level);
    }
}
HRESULT lockMirroredLevel(uint32_t address,uint32_t level,const D3DSURFACE_DESC& desc,const D3DLOCKED_RECT& native,const RECT* rect,uint32_t flags,uint32_t output){
    uint32_t rows=blockCompressed(desc.Format)?(desc.Height+3)/4:desc.Height,bytes=rowBytes(desc.Format,desc.Width);
    if(native.Pitch<=0||static_cast<uint32_t>(native.Pitch)<bytes||!rows)throw std::runtime_error("Invalid D3D9 lock pitch");
    auto found=textureMirrors.find(lockKey(address,level));
    if(found==textureMirrors.end()){
        uint64_t size=uint64_t(native.Pitch)*rows;if(size>0x7fffffff)throw std::runtime_error("D3D9 lock allocation too large");
        uint32_t guest=allocateGuest(uint32_t(size));std::memset(pointer(guest),0,size_t(size));
        found=textureMirrors.emplace(lockKey(address,level),TextureMirror{guest,uint32_t(native.Pitch),bytes,rows}).first;
    }
    const auto& mirror=found->second;
    if(mirror.pitch!=static_cast<uint32_t>(native.Pitch))throw std::runtime_error("System-memory texture pitch changed between locks");
    uint32_t top=rect?uint32_t(rect->top):0,left=rect?uint32_t(rect->left):0,lockRows=rect?uint32_t(rect->bottom-rect->top):rows;
    uint32_t offset=(blockCompressed(desc.Format)?top/4:top)*mirror.pitch+(rect?rowBytes(desc.Format,left):0);
    if(blockCompressed(desc.Format))lockRows=(lockRows+3)/4;
    uint32_t lockBytes=rect?rowBytes(desc.Format,uint32_t(rect->right-rect->left)):bytes;
    if(found->second.stale&&!(flags&D3DLOCK_DISCARD)){
        for(uint32_t row=0;row<lockRows;++row)std::memcpy(static_cast<uint8_t*>(pointer(mirror.guest+offset))+size_t(row)*mirror.pitch,static_cast<const uint8_t*>(native.pBits)+size_t(row)*native.Pitch,lockBytes);
        if(!rect)found->second.stale=false;
    }else if(!rect)found->second.stale=false;
    resourceLocks.emplace(lockKey(address,level),ResourceLock{native.pBits,mirror.guest+offset,mirror.pitch*lockRows,mirror.pitch,lockBytes,lockRows,flags,{},{},0,true});
    write(output,mirror.pitch);write(output+4,mirror.guest+offset);return D3D_OK;
}
HRESULT lockTexture(uint32_t address,uint32_t level,uint32_t output,const RECT* rect,uint32_t flags){
    if(!output||resourceLocks.count(lockKey(address,level)))return D3DERR_INVALIDCALL;
    auto texture=nativeObject<IDirect3DTexture9>(address);D3DSURFACE_DESC desc{};HRESULT status=texture->GetLevelDesc(level,&desc);if(FAILED(status))return status;
    D3DLOCKED_RECT lock{};status=texture->LockRect(level,&lock,rect,flags);if(FAILED(status))return status;
    // Movie planes (Bink frame buffers are single-channel textures): which ones are locked, how.
    if(desc.Format==D3DFMT_A8||desc.Format==D3DFMT_L8)planeLocks.insert(lockKey(address,level));
    if(desc.Format==D3DFMT_A8||desc.Format==D3DFMT_L8){static unsigned logged=0;if(++logged<=24)
        NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","Plane lock tex=%08x level=%u %ux%u fmt=%u pool=%u usage=%x flags=%x",address,level,desc.Width,desc.Height,desc.Format,desc.Pool,desc.Usage,flags);}
    if(desc.Pool==D3DPOOL_SYSTEMMEM&&!compressionView(address).texture)return lockMirroredLevel(address,level,desc,lock,rect,flags,output);
    return lockPixels(address,level,desc,lock,rect,flags,output);
}
// Volume textures (3D LUTs and the like): the guest gets a buffer with the
// native row and slice pitches, copied back slice by slice at UnlockBox.
struct VolumeLock {void* native;uint32_t guest,rowPitch,slicePitch,rowBytes,rows,depth,flags;};
std::map<uint64_t,VolumeLock> volumeLocks;
HRESULT lockVolume(uint32_t address,uint32_t level,uint32_t output,const D3DBOX* box,uint32_t flags){
    if(!output||volumeLocks.count(lockKey(address,level)))return D3DERR_INVALIDCALL;
    auto texture=nativeObject<IDirect3DVolumeTexture9>(address);D3DVOLUME_DESC desc{};HRESULT status=texture->GetLevelDesc(level,&desc);if(FAILED(status))return status;
    D3DLOCKED_BOX native{};status=texture->LockBox(level,&native,box,flags);if(FAILED(status))return status;
    uint32_t width=box?box->Right-box->Left:desc.Width,height=box?box->Bottom-box->Top:desc.Height,depth=box?box->Back-box->Front:desc.Depth;
    uint32_t rows=blockCompressed(desc.Format)?(height+3)/4:height,bytes=rowBytes(desc.Format,width);
    if(native.RowPitch<=0||native.SlicePitch<=0||static_cast<uint32_t>(native.RowPitch)<bytes||!rows||!depth)throw std::runtime_error("Invalid D3D9 volume lock pitch");
    uint64_t size=uint64_t(native.SlicePitch)*depth;if(size>0x7fffffff)throw std::runtime_error("D3D9 volume lock allocation too large");
    uint32_t temporary=allocateGuest(uint32_t(size));
    for(uint32_t z=0;z<depth;++z)for(uint32_t row=0;row<rows;++row){
        size_t at=size_t(z)*native.SlicePitch+size_t(row)*native.RowPitch;
        if(flags&D3DLOCK_DISCARD)std::memset(static_cast<uint8_t*>(pointer(temporary))+at,0,bytes);
        else std::memcpy(static_cast<uint8_t*>(pointer(temporary))+at,static_cast<const uint8_t*>(native.pBits)+at,bytes);
    }
    volumeLocks.emplace(lockKey(address,level),VolumeLock{native.pBits,temporary,uint32_t(native.RowPitch),uint32_t(native.SlicePitch),bytes,rows,depth,flags});
    write(output,uint32_t(native.RowPitch));write(output+4,uint32_t(native.SlicePitch));write(output+8,temporary);return D3D_OK;
}
HRESULT unlockVolume(uint32_t address,uint32_t level,IDirect3DVolumeTexture9* texture){
    auto lock=volumeLocks.find(lockKey(address,level));if(lock==volumeLocks.end())return D3DERR_INVALIDCALL;
    auto& data=lock->second;
    if(!(data.flags&D3DLOCK_READONLY))for(uint32_t z=0;z<data.depth;++z)for(uint32_t row=0;row<data.rows;++row){
        size_t at=size_t(z)*data.slicePitch+size_t(row)*data.rowPitch;
        std::memcpy(static_cast<uint8_t*>(data.native)+at,static_cast<const uint8_t*>(pointer(data.guest))+at,data.rowBytes);
    }
    HRESULT status=texture->UnlockBox(level);freeGuest(data.guest);volumeLocks.erase(lock);return status;
}
HRESULT lockCube(uint32_t address,uint32_t face,uint32_t level,uint32_t output,const RECT* rect,uint32_t flags){
    uint32_t subresource=face*32+level;if(!output||resourceLocks.count(lockKey(address,subresource)))return D3DERR_INVALIDCALL;
    auto texture=nativeObject<IDirect3DCubeTexture9>(address);D3DSURFACE_DESC desc{};HRESULT status=texture->GetLevelDesc(level,&desc);if(FAILED(status))return status;
    D3DLOCKED_RECT lock{};status=texture->LockRect(static_cast<D3DCUBEMAP_FACES>(face),level,&lock,rect,flags);if(FAILED(status))return status;
    return lockPixels(address,subresource,desc,lock,rect,flags,output);
}
HRESULT lockSurface(uint32_t address,uint32_t output,const RECT* rect,uint32_t flags){
    if(!output||resourceLocks.count(lockKey(address,0)))return D3DERR_INVALIDCALL;
    staleTextureMirrors(address);   // written through the surface: the texture's copy is behind
    auto surface=nativeObject<IDirect3DSurface9>(address);D3DSURFACE_DESC desc{};HRESULT status=surface->GetDesc(&desc);if(FAILED(status))return status;
    D3DLOCKED_RECT lock{};status=surface->LockRect(&lock,rect,flags);if(FAILED(status))return status;return lockPixels(address,0,desc,lock,rect,flags,output);
}
template<class Buffer,class Desc>HRESULT lockBuffer(uint32_t address,uint32_t offset,uint32_t size,uint32_t output,uint32_t flags){
    if(!output||resourceLocks.count(lockKey(address,0)))return D3DERR_INVALIDCALL;
    auto buffer=nativeObject<Buffer>(address);Desc desc{};HRESULT status=buffer->GetDesc(&desc);if(FAILED(status))return status;
    if(offset>desc.Size||(size&&size>desc.Size-offset))return D3DERR_INVALIDCALL;
    // Dynamic write-only buffers (particles, HUD, skids: locked many times a
    // frame) keep one guest copy for their lifetime. Every write reaches the
    // native buffer through these locks, so the copy already holds what the
    // native one does: no allocation and, above all, no read back from the
    // mapped GPU memory (uncached on Android) before the game writes.
    constexpr DWORD streaming=D3DUSAGE_DYNAMIC|D3DUSAGE_WRITEONLY;
    auto& entry=objects.at(address);
    if((desc.Usage&streaming)==streaming&&!entry.mirror){
        entry.mirror=allocateGuest(desc.Size);std::memset(pointer(entry.mirror),0,desc.Size);
    }
    void* native=nullptr;status=buffer->Lock(offset,size,&native,flags);if(FAILED(status))return status;
    if(!size)size=desc.Size-offset;
    if(entry.mirror){
        resourceLocks.emplace(lockKey(address,0),ResourceLock{native,entry.mirror+offset,size,size,size,1,flags,{},{},0,true});
        write(output,entry.mirror+offset);return D3D_OK;
    }
    uint32_t temporary=allocateGuest(size);
    if(!(flags&D3DLOCK_DISCARD))std::memcpy(pointer(temporary),native,size);
    resourceLocks.emplace(lockKey(address,0),ResourceLock{native,temporary,size,size,size,1,flags});write(output,temporary);return D3D_OK;
}
// Diagnostic: the first draws that sample movie planes (L8 textures in the
// default pool) write their shaders, constants and vertices to files/ so they
// can be disassembled on a PC. Movies show without colour on Adreno.
void movieDrawProbe(IDirect3DDevice9* device,const void* vertices,uint32_t stride){
    static unsigned dumped=0;if(dumped>=3)return;
    bool movie=false;std::string stages;
    for(DWORD stage=0;stage<8;++stage){
        IDirect3DBaseTexture9* base=nullptr;if(FAILED(device->GetTexture(stage,&base))||!base)continue;
        D3DSURFACE_DESC desc{};IDirect3DTexture9* texture=nullptr;
        if(SUCCEEDED(base->QueryInterface(__uuidof(IDirect3DTexture9),reinterpret_cast<void**>(&texture)))&&texture){
            texture->GetLevelDesc(0,&desc);texture->Release();
            if(desc.Format==D3DFMT_L8&&desc.Pool==D3DPOOL_DEFAULT)movie=true;
            char line[160];DWORD addressU=0,minFilter=0;device->GetSamplerState(stage,D3DSAMP_ADDRESSU,&addressU);device->GetSamplerState(stage,D3DSAMP_MINFILTER,&minFilter);
            std::snprintf(line,sizeof line," s%u:%ux%u fmt=%u pool=%u addr=%u min=%u",unsigned(stage),desc.Width,desc.Height,unsigned(desc.Format),unsigned(desc.Pool),unsigned(addressU),unsigned(minFilter));stages+=line;
        }
        base->Release();
    }
    if(!movie)return;
    {char site[16];for(unsigned i=0,found=0;i<96&&found<10;++i){uint32_t value=0;std::memcpy(&value,pointer(g_esp+i*4),4);   // Blur.exe return addresses
        if(value>=0x401000u&&value<0x88F2A5u){std::snprintf(site,sizeof site," @%08x",value);stages+=site;++found;}}}
    ++dumped;
    {std::string calls;char item[48];for(uint32_t i=0;i<48;++i){const auto& c=deviceCallRing[(deviceCallNext+i)%48];std::snprintf(item,sizeof item," %u(%x,%x,%x)",c.method,c.a1,c.a2,c.a3);calls+=item;}
     NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","Movie draw %u device calls:%s",dumped+0,calls.c_str());}
    std::string path="/storage/emulated/0/Android/data/com.androidevolved.blur/files/movie_draw_"+std::to_string(dumped)+".bin";
    FILE* out=std::fopen(path.c_str(),"wb");if(!out)return;
    auto section=[&](const char* tag,const void* data,uint32_t size){std::fwrite(tag,1,4,out);std::fwrite(&size,4,1,out);if(size)std::fwrite(data,1,size,out);};
    IDirect3DPixelShader9* ps=nullptr;IDirect3DVertexShader9* vs=nullptr;device->GetPixelShader(&ps);device->GetVertexShader(&vs);
    std::vector<uint8_t> bytes;UINT size=0;
    if(ps){ps->GetFunction(nullptr,&size);bytes.resize(size);ps->GetFunction(bytes.data(),&size);section("PSHD",bytes.data(),size);ps->Release();}
    if(vs){size=0;vs->GetFunction(nullptr,&size);bytes.resize(size);vs->GetFunction(bytes.data(),&size);section("VSHD",bytes.data(),size);vs->Release();}
    float constants[32*4]{};device->GetPixelShaderConstantF(0,constants,32);section("PSC0",constants,sizeof constants);
    float vconstants[32*4]{};device->GetVertexShaderConstantF(0,vconstants,32);section("VSC0",vconstants,sizeof vconstants);
    DWORD fvf=0;device->GetFVF(&fvf);section("FVF_",&fvf,4);
    IDirect3DVertexDeclaration9* declaration=nullptr;device->GetVertexDeclaration(&declaration);
    if(declaration){D3DVERTEXELEMENT9 elements[MAXD3DDECLLENGTH+1];UINT count=0;declaration->GetDeclaration(elements,&count);section("DECL",elements,count*sizeof(D3DVERTEXELEMENT9));declaration->Release();}
    if(vertices&&stride)section("VERT",vertices,stride*4);
    {DWORD states[8][34]{};for(DWORD stage=0;stage<8;++stage)for(DWORD type=1;type<34;++type)device->GetTextureStageState(stage,D3DTEXTURESTAGESTATETYPE(type),&states[stage][type]);section("TSS_",states,sizeof states);
     DWORD render[256]{};for(DWORD type=0;type<256;++type)device->GetRenderState(D3DRENDERSTATETYPE(type),&render[type]);section("RS__",render,sizeof render);}
    std::fclose(out);
    NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","Movie draw %u dumped: ps=%p vs=%p fvf=%x stride=%u%s",dumped,static_cast<void*>(ps),static_cast<void*>(vs),unsigned(fvf),stride,stages.c_str());
}
// Shader creation that DXVK refuses: the game keeps a null handle and draws
// without the shader. Logged, with the bytecode written to files/ (first few).
void shaderCreated(const char* kind,uint32_t code,HRESULT status){
    static unsigned created=0,failed=0;
    if(SUCCEEDED(status)){++created;return;}
    ++failed;uint32_t tokens=0;
    for(uint32_t i=1;i<65536&&code;){uint32_t t=0;std::memcpy(&t,pointer(code+i*4),4);
        if(t==0x0000ffffu){tokens=i+1;break;}
        if((t&0xffffu)==0xfffeu){i+=1+(t>>16);continue;}
        ++i;}
    uint32_t version=0;if(code)std::memcpy(&version,pointer(code),4);
    NFS_RUNTIME_LOG(ANDROID_LOG_ERROR,"BLUR","Create%sShader failed %08x: code=%08x version=%08x tokens=%u (created %u, failed %u)",kind,unsigned(status),code,version,tokens,created,failed);
    if(failed<=6&&tokens){
        std::string path="/storage/emulated/0/Android/data/com.androidevolved.blur/files/bad_shader_"+std::to_string(failed)+".bin";
        if(FILE* out=std::fopen(path.c_str(),"wb")){std::fwrite(pointer(code),4,tokens,out);std::fclose(out);}
    }
}
