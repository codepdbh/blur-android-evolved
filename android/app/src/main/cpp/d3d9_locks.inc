struct ResourceLock {void* native;uint32_t guest,size,pitch,rowBytes,rows,flags;CompressedView compressed{};RECT rectangle{};bool mirrored=false;};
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
// CPU-decoded DXT levels: the guest locks the compressed copy only. The native
// (decoded) level is locked, written and unlocked at the guest's unlock, and
// only if the guest changed the bytes: Blur relocks the levels of a track's
// textures to read them back, which costs nothing this way.
void recordLockTime(const char* key,std::chrono::steady_clock::time_point started,uint32_t weight=1);
// Texture and buffer locks (~1500 a second in a race) are timed one in 16.
uint32_t lockTimingTick=0;
inline bool sampleLockTime(){return (++lockTimingTick&15u)==0;}
HRESULT lockCompressed(uint32_t address,uint32_t subresource,const RECT* rect,uint32_t flags,uint32_t output){
    auto view=compressionView(address);
    if(subresource){view.level=subresource%32;view.face=subresource/32;}
    auto& texture=*view.texture;uint32_t fullWidth=texture.mipWidth(view.level),fullHeight=texture.mipHeight(view.level);
    RECT region=rect?*rect:RECT{0,0,static_cast<LONG>(fullWidth),static_cast<LONG>(fullHeight)};
    if(region.left<0||region.top<0||region.right>static_cast<LONG>(fullWidth)||region.bottom>static_cast<LONG>(fullHeight)||region.right<=region.left||region.bottom<=region.top)
        throw std::runtime_error("Invalid compressed lock rectangle");
    if((region.left%4)||(region.top%4)||(region.right%4&&region.right!=static_cast<LONG>(fullWidth))||(region.bottom%4&&region.bottom!=static_cast<LONG>(fullHeight)))
        throw std::runtime_error("Compressed lock rectangle must follow block boundaries");
    uint32_t pitch=texture.pitch(view.level),rows=(region.bottom-region.top+3)/4,bytes=((region.right-region.left+3)/4)*texture.blockBytes();
    uint32_t temporary=allocateGuest(pitch*rows),offset=(region.top/4)*pitch+(region.left/4)*texture.blockBytes();
    {auto started=std::chrono::steady_clock::now();texture.acquire(view.face,view.level);recordLockTime("dxt acquire (file read)",started);}
    auto& raw=texture.bytes(view.face,view.level);
    for(uint32_t row=0;row<rows;++row)std::memcpy(static_cast<uint8_t*>(pointer(temporary))+row*pitch,raw.data()+offset+row*pitch,bytes);
    resourceLocks.emplace(lockKey(address,subresource),ResourceLock{nullptr,temporary,pitch*rows,pitch,bytes,rows,flags,view,region});
    write(output,pitch);write(output+4,temporary);return D3D_OK;
}
HRESULT lockPixels(uint32_t address,uint32_t subresource,const D3DSURFACE_DESC& desc,
                   const D3DLOCKED_RECT& native,const RECT* rect,uint32_t flags,uint32_t output){
    uint32_t width=rect?rect->right-rect->left:desc.Width,height=rect?rect->bottom-rect->top:desc.Height;
    uint32_t rows=blockCompressed(desc.Format)?(height+3)/4:height,bytes=rowBytes(desc.Format,width);
    if(native.Pitch<=0||static_cast<uint32_t>(native.Pitch)<bytes||!rows)throw std::runtime_error("Invalid D3D9 lock pitch");
    uint64_t size=uint64_t(native.Pitch)*rows;if(size>0x7fffffff)throw std::runtime_error("D3D9 lock allocation too large");
    uint32_t temporary=allocateGuest(size);
    if(!(flags&D3DLOCK_DISCARD))for(uint32_t row=0;row<rows;++row)std::memcpy(static_cast<uint8_t*>(pointer(temporary))+row*native.Pitch,static_cast<const uint8_t*>(native.pBits)+row*native.Pitch,bytes);
    resourceLocks.emplace(lockKey(address,subresource),ResourceLock{native.pBits,temporary,static_cast<uint32_t>(size),static_cast<uint32_t>(native.Pitch),bytes,rows,flags});
    write(output,native.Pitch);write(output+4,temporary);return D3D_OK;
}
// D3DLOCK_DXVK_OVERWRITE (android/dxvk patch): a decoded level locked whole is
// rewritten whole, so DXVK need not read an evicted level back from the GPU
// and wait for it.
constexpr uint32_t lockOverwrite=0x40000000;
HRESULT lockNativeLevel(uint32_t address,uint32_t subresource,const RECT& region,bool whole,D3DLOCKED_RECT& locked){
    uint32_t flags=whole?lockOverwrite:0;const RECT* rect=whole?nullptr:&region;
    switch(objects.at(address).kind){
    case Kind::Texture:return nativeObject<IDirect3DTexture9>(address)->LockRect(subresource,&locked,rect,flags);
    case Kind::Cube:return nativeObject<IDirect3DCubeTexture9>(address)->LockRect(static_cast<D3DCUBEMAP_FACES>(subresource/32),subresource%32,&locked,rect,flags);
    case Kind::Surface:return nativeObject<IDirect3DSurface9>(address)->LockRect(&locked,rect,flags);
    default:throw std::runtime_error("Compressed lock on an unexpected object");
    }
}
void unlockNativeLevel(uint32_t address,uint32_t subresource){
    switch(objects.at(address).kind){
    case Kind::Texture:nativeObject<IDirect3DTexture9>(address)->UnlockRect(subresource);break;
    case Kind::Cube:nativeObject<IDirect3DCubeTexture9>(address)->UnlockRect(static_cast<D3DCUBEMAP_FACES>(subresource/32),subresource%32);break;
    default:nativeObject<IDirect3DSurface9>(address)->UnlockRect();break;
    }
}
// Returns whether the native resource is locked (and the caller unlocks it).
bool copyLockBack(uint32_t address,uint32_t subresource){
    auto lock=resourceLocks.find(lockKey(address,subresource));if(lock==resourceLocks.end())throw std::runtime_error("D3D9 unlock without guest lock");
    auto& data=lock->second;
    if(data.compressed.texture){
        auto& texture=*data.compressed.texture;auto& raw=texture.bytes(data.compressed.face,data.compressed.level);
        uint32_t offset=(data.rectangle.top/4)*data.pitch+(data.rectangle.left/4)*texture.blockBytes();bool changed=false;
        if(!(data.flags&D3DLOCK_READONLY))for(uint32_t row=0;row<data.rows;++row){
            uint8_t* target=raw.data()+offset+row*data.pitch;const uint8_t* source=static_cast<const uint8_t*>(pointer(data.guest))+row*data.pitch;
            if(std::memcmp(target,source,data.rowBytes)){std::memcpy(target,source,data.rowBytes);changed=true;}}
        bool fresh=texture.stored.at(data.compressed.face*texture.levels+data.compressed.level)==CompressedTexture::none;
        // A left-out level (texture detail) has no native level: only its compressed copy is kept.
        // The others go to the native level `skip` below; a surface already is that level.
        if(texture.skip&&!texture.dropped(data.compressed.level)&&objects.at(address).kind!=Kind::Surface)subresource=data.compressed.face*32+texture.nativeLevel(data.compressed.level);
        if(!texture.dropped(data.compressed.level)&&(changed||(fresh&&!(data.flags&D3DLOCK_READONLY)))){
            uint32_t width=texture.mipWidth(data.compressed.level),height=texture.mipHeight(data.compressed.level);
            bool whole=data.rectangle.left==0&&data.rectangle.top==0&&data.rectangle.right==static_cast<LONG>(width)&&data.rectangle.bottom==static_cast<LONG>(height);
            auto decodeStarted=std::chrono::steady_clock::now();
            D3DLOCKED_RECT native{};HRESULT status=lockNativeLevel(address,subresource,data.rectangle,whole,native);
            if(FAILED(status))throw std::runtime_error("Native lock of a decoded DXT level failed: "+std::to_string(uint32_t(status)));
            if(native.Pitch<=0||static_cast<uint32_t>(native.Pitch)<static_cast<uint32_t>(data.rectangle.right-data.rectangle.left)*(texture.mode()==1?2:4))throw std::runtime_error("Invalid decoded texture pitch");
            uint8_t* target=static_cast<uint8_t*>(native.pBits);   // the rectangle's origin, as the decoder expects
            if(texture.mode()==1)decodeDXT1Rect16(width,height,raw.data(),raw.size(),uint32_t(data.rectangle.left),uint32_t(data.rectangle.top),
                          uint32_t(data.rectangle.right),uint32_t(data.rectangle.bottom),target,uint32_t(native.Pitch));
            else decodeDXTRect(texture.mode(),width,height,raw.data(),raw.size(),uint32_t(data.rectangle.left),uint32_t(data.rectangle.top),
                          uint32_t(data.rectangle.right),uint32_t(data.rectangle.bottom),target,uint32_t(native.Pitch));
            unlockNativeLevel(address,subresource);
            char key[48];std::snprintf(key,sizeof key,"dxt decode %ux%u",width,height);recordLockTime(key,decodeStarted);
        }
        {auto started=std::chrono::steady_clock::now();texture.release(data.compressed.face,data.compressed.level,changed);recordLockTime("dxt release (file write)",started);}
        return false;
    }
    {static unsigned logged=0;if(planeLocks.count(lockKey(address,subresource))&&logged<60){static std::map<uint64_t,uint32_t> lastHash;
        // first bytes of each row of single-channel locks: does Bink write anything?
        uint32_t h=2166136261u,nonzero=0;const uint8_t* g=static_cast<const uint8_t*>(pointer(data.guest));
        for(uint32_t r=0;r<data.rows;++r)for(uint32_t i=0;i<data.rowBytes;++i){uint8_t b=g[r*data.pitch+i];h=(h^b)*16777619u;nonzero+=b!=0;}
        auto& previous=lastHash[lockKey(address,subresource)];if(previous!=h){previous=h;++logged;NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","Unlock %08x sub=%u %ux%u fnv=%08x nonzero=%u flags=%x",address,subresource,data.rowBytes,data.rows,h,nonzero,data.flags);}}}
    if(!(data.flags&D3DLOCK_READONLY))for(uint32_t row=0;row<data.rows;++row)
        std::memcpy(static_cast<uint8_t*>(data.native)+row*data.pitch,static_cast<const uint8_t*>(pointer(data.guest))+row*data.pitch,data.rowBytes);
    return true;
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
// Small read backs (Blur copies its 1x1 R32F scene luminance to system memory
// every frame for the auto exposure) go round a ring of system-memory surfaces.
// The lock then takes the newest copy the GPU has finished, a frame or two
// old, instead of waiting for the whole frame to render: that wait was ~33 ms
// of every race frame on an Adreno 610, a third of the game thread.
struct Readback {uint32_t texture=0,level=0;std::array<IDirect3DSurface9*,3> ring{};std::array<bool,3> written{};unsigned next=0;bool delivered=false;};
std::map<uint64_t,Readback> readbacks;   // by lockKey(texture,level); the guest's surface handles come and go
void dropReadbacks(uint32_t address){   // a retired texture; 0: all of them
    for(auto it=readbacks.begin();it!=readbacks.end();){
        if(address&&it->second.texture!=address){++it;continue;}
        for(auto* surface:it->second.ring)if(surface)surface->Release();it=readbacks.erase(it);
    }
}
// The texture and level behind a guest surface handle.
bool surfaceLevel(uint32_t surface,uint32_t& texture,uint32_t& level){
    auto found=objects.find(surface);if(found==objects.end()||!found->second.parent)return false;
    auto parent=objects.find(found->second.parent);if(parent==objects.end()||parent->second.kind!=Kind::Texture)return false;
    auto* container=static_cast<IDirect3DTexture9*>(parent->second.native);
    for(uint32_t candidate=0;candidate<container->GetLevelCount();++candidate){IDirect3DSurface9* native=nullptr;
        if(FAILED(container->GetSurfaceLevel(candidate,&native)))continue;bool same=native==found->second.native;native->Release();
        if(same){texture=found->second.parent;level=candidate;return true;}}
    return false;
}
// GetRenderTargetData into a small system-memory level: queued, not waited for.
bool queueReadback(IDirect3DDevice9* device,IDirect3DSurface9* source,uint32_t destination,HRESULT& status){
    auto found=objects.find(destination);if(found==objects.end()||!found->second.parent||!source)return false;
    auto* target=static_cast<IDirect3DSurface9*>(found->second.native);D3DSURFACE_DESC desc{};
    if(FAILED(target->GetDesc(&desc))||desc.Pool!=D3DPOOL_SYSTEMMEM||desc.Width*desc.Height>1024)return false;
    uint32_t texture=0,level=0;if(!surfaceLevel(destination,texture,level))return false;
    auto it=readbacks.find(lockKey(texture,level));
    if(it==readbacks.end()){
        Readback readback;readback.texture=texture;readback.level=level;
        for(auto& slot:readback.ring)if(FAILED(device->CreateOffscreenPlainSurface(desc.Width,desc.Height,desc.Format,D3DPOOL_SYSTEMMEM,&slot,nullptr))){
            for(auto* surface:readback.ring)if(surface)surface->Release();return false;}
        it=readbacks.emplace(lockKey(texture,level),readback).first;
        NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","Read back %ux%u fmt%u into texture %08x level %u: ring of %zu, no frame wait",desc.Width,desc.Height,desc.Format,texture,level,readback.ring.size());
    }
    auto& readback=it->second;status=device->GetRenderTargetData(source,readback.ring[readback.next]);
    if(SUCCEEDED(status)){readback.written[readback.next]=true;readback.next=(readback.next+1)%readback.ring.size();}
    return true;
}
// Before a lock of the texture level: the newest finished copy into the level.
void resolveReadback(uint32_t texture,uint32_t level){
    {auto it=readbacks.find(lockKey(texture,level));if(it==readbacks.end())return;
        auto& readback=it->second;
        // Each look at a copy costs a full wait for DXVK's CS thread (it syncs
        // before mapping an idle resource): refresh the value one lock in 8,
        // still several times a second for an exposure that adapts over seconds.
        static unsigned locks=0;if(readback.delivered&&(++locks&7u))return;
        const unsigned count=unsigned(readback.ring.size());
        for(unsigned age=1;age<=count;++age){
            unsigned slot=(readback.next+count-age)%count;if(!readback.written[slot])continue;
            // Wait only the first time, when no older value exists yet.
            DWORD flags=D3DLOCK_READONLY|(readback.delivered?D3DLOCK_DONOTWAIT:0);
            D3DLOCKED_RECT copy{};if(FAILED(readback.ring[slot]->LockRect(&copy,nullptr,flags)))continue;
            auto* target=nativeObject<IDirect3DTexture9>(texture);D3DSURFACE_DESC desc{};D3DLOCKED_RECT into{};
            if(SUCCEEDED(target->GetLevelDesc(level,&desc))&&SUCCEEDED(target->LockRect(level,&into,nullptr,0))){
                uint32_t rows=desc.Height,bytes=rowBytes(desc.Format,desc.Width);
                for(uint32_t row=0;row<rows;++row)std::memcpy(static_cast<uint8_t*>(into.pBits)+size_t(row)*into.Pitch,static_cast<const uint8_t*>(copy.pBits)+size_t(row)*copy.Pitch,bytes);
                target->UnlockRect(level);readback.delivered=true;
            }
            readback.ring[slot]->UnlockRect();
            // This copy and the older ones are used up.
            for(unsigned older=age;older<=count;++older)readback.written[(readback.next+count-older)%count]=false;
            break;
        }
        return;
    }
}
void dropTextureMirrors(uint32_t address){   // 0: all of them
    dropReadbacks(address);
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
    resourceLocks.emplace(lockKey(address,level),ResourceLock{native.pBits,mirror.guest+offset,mirror.pitch*lockRows,mirror.pitch,lockBytes,lockRows,flags,{},{},true});
    write(output,mirror.pitch);write(output+4,mirror.guest+offset);return D3D_OK;
}
// Test switches for A/B runs without a rebuild: words in files/blur_flags
// (adb push), read once at the first use. Absent file: every switch off.
bool testFlag(const char* name){
    static const std::string words=[]{
        std::string text;
        if(FILE* input=std::fopen("/storage/emulated/0/Android/data/com.androidevolved.blur/files/blur_flags","r")){
            char buffer[512];size_t n=std::fread(buffer,1,sizeof buffer-1,input);buffer[n]=0;text=std::string(" ")+buffer+" ";std::fclose(input);
            for(char& c:text)if(c=='\n'||c=='\r'||c=='\t'||c==',')c=' ';
            NFS_RUNTIME_LOG(ANDROID_LOG_WARN,"BLUR","Test flags:%s",text.c_str());
        }
        return text;
    }();
    return words.find(std::string(" ")+name+" ")!=std::string::npos;
}
// Which D3D9 features the game uses, each logged once (GPU hang hunt on the
// Adreno 610: kgsl reports "GPU hang detected" a few times per session).
void noteFeature(const char* what,uint32_t a,uint32_t b){
    static std::set<std::tuple<std::string,uint32_t,uint32_t>> seen;
    if(seen.size()>400||!seen.insert({what,a,b}).second)return;
    NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","Feature %s %u %u",what,a,b);
}
// Lock timing by kind of resource (logged every 10 s, the 8 costliest): which
// locks make the native side wait for DXVK's CS thread or the GPU.
void recordLockTime(const char* key,std::chrono::steady_clock::time_point started,uint32_t weight){
    struct LockStat{uint64_t count=0,nanos=0;};static std::map<std::string,LockStat> stats;
    auto now=std::chrono::steady_clock::now();auto& stat=stats[key];stat.count+=weight;
    stat.nanos+=weight*uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(now-started).count());
    static auto reportedAt=now;if(now-reportedAt>std::chrono::seconds(10)){reportedAt=now;
        std::vector<std::pair<uint64_t,std::string>> top;for(auto& [k,v]:stats)top.push_back({v.nanos,k});std::sort(top.rbegin(),top.rend());
        for(size_t i=0;i<top.size()&&i<8;++i)NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","Locks: %s x%llu %.1f ms",top[i].second.c_str(),static_cast<unsigned long long>(stats[top[i].second].count),top[i].first/1e6);
        stats.clear();
    }
}
HRESULT lockTexture(uint32_t address,uint32_t level,uint32_t output,const RECT* rect,uint32_t flags){
    if(!output||resourceLocks.count(lockKey(address,level)))return D3DERR_INVALIDCALL;
    if(compressionView(address).texture)return lockCompressed(address,level,rect,flags,output);
    auto texture=nativeObject<IDirect3DTexture9>(address);D3DSURFACE_DESC desc{};HRESULT status=texture->GetLevelDesc(level,&desc);if(FAILED(status))return status;
    if(!readbacks.empty()){auto started=std::chrono::steady_clock::now();resolveReadback(address,level);recordLockTime("readback resolve",started);}
    const bool timed=sampleLockTime();auto lockStarted=timed?std::chrono::steady_clock::now():std::chrono::steady_clock::time_point{};
    D3DLOCKED_RECT lock{};status=texture->LockRect(level,&lock,rect,flags);if(FAILED(status))return status;
    if(timed){char key[96];std::snprintf(key,sizeof key,"tex %ux%u L%u fmt%u pool%u use%x fl%x%s",desc.Width,desc.Height,level,desc.Format,desc.Pool,desc.Usage,flags,rect?" rect":"");recordLockTime(key,lockStarted,16);}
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
    if(compressionView(address).texture)return lockCompressed(address,subresource,rect,flags,output);
    auto texture=nativeObject<IDirect3DCubeTexture9>(address);D3DSURFACE_DESC desc{};HRESULT status=texture->GetLevelDesc(level,&desc);if(FAILED(status))return status;
    const bool timed=sampleLockTime();auto lockStarted=timed?std::chrono::steady_clock::now():std::chrono::steady_clock::time_point{};
    D3DLOCKED_RECT lock{};status=texture->LockRect(static_cast<D3DCUBEMAP_FACES>(face),level,&lock,rect,flags);if(FAILED(status))return status;
    if(timed){char key[96];std::snprintf(key,sizeof key,"cube %u L%u fmt%u pool%u use%x fl%x",desc.Width,level,desc.Format,desc.Pool,desc.Usage,flags);recordLockTime(key,lockStarted,16);}
    return lockPixels(address,subresource,desc,lock,rect,flags,output);
}
HRESULT lockSurface(uint32_t address,uint32_t output,const RECT* rect,uint32_t flags){
    if(!output||resourceLocks.count(lockKey(address,0)))return D3DERR_INVALIDCALL;
    if(!readbacks.empty()){uint32_t texture=0,level=0;if(surfaceLevel(address,texture,level))resolveReadback(texture,level);}
    staleTextureMirrors(address);   // written through the surface: the texture's copy is behind
    if(compressionView(address).texture)return lockCompressed(address,0,rect,flags,output);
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
    // Blur locks a 128 KB streaming buffer whole with no flags ~18 times a
    // second, and each lock waited ~3.6 ms for the GPU to finish its last
    // draw. The copy above holds the whole buffer and the unlock writes the
    // whole locked range, so a fresh (discarded) buffer ends up identical.
    if(entry.mirror&&!(flags&(D3DLOCK_NOOVERWRITE|D3DLOCK_READONLY|D3DLOCK_DISCARD))&&offset==0&&(!size||size==desc.Size)&&!testFlag("vb_nodiscard"))
        flags|=D3DLOCK_DISCARD;
    const bool timed=sampleLockTime();auto lockStarted=timed?std::chrono::steady_clock::now():std::chrono::steady_clock::time_point{};
    void* native=nullptr;status=buffer->Lock(offset,size,&native,flags);if(FAILED(status))return status;
    if(timed){char key[96];std::snprintf(key,sizeof key,"%s %u pool%u use%x fl%x%s",std::is_same_v<Desc,D3DVERTEXBUFFER_DESC>?"vb":"ib",desc.Size,desc.Pool,desc.Usage,flags,size&&size<desc.Size?" part":"");recordLockTime(key,lockStarted,16);}
    if(!size)size=desc.Size-offset;
    if(entry.mirror){
        resourceLocks.emplace(lockKey(address,0),ResourceLock{native,entry.mirror+offset,size,size,size,1,flags,{},{},true});
        write(output,entry.mirror+offset);return D3D_OK;
    }
    uint32_t temporary=allocateGuest(size);
    if(!(flags&D3DLOCK_DISCARD))std::memcpy(pointer(temporary),native,size);
    resourceLocks.emplace(lockKey(address,0),ResourceLock{native,temporary,size,size,size,1,flags});write(output,temporary);return D3D_OK;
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
