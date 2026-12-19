#include "audio_mixer.h"
constexpr uint32_t soundMethodBase=0x7c000000;
constexpr uint32_t soundBadFormat=0x88780064;
PcmMixer soundMixer;
struct SoundObject {
    uint32_t kind,table,references=1,flags=0,guestSamples=0,volume=0,pan=0;
    std::shared_ptr<PcmVoice> voice;
    bool locked=false;
    uint32_t lockOffset=0,lockBytes=0;
    std::chrono::steady_clock::time_point lastPublish{};
    std::chrono::microseconds maxPublishGap{};
};
std::map<uint32_t,SoundObject> soundObjects;
std::map<uint32_t,uint32_t> soundMethodCalls;
uint32_t soundToken{};
#ifdef __ANDROID__
AAudioStream* soundStream=nullptr;
int32_t soundLastXruns=0;
std::atomic<uint32_t> soundCallbackPeakUs{0};
aaudio_data_callback_result_t soundCallback(AAudioStream*,void*,void* data,int32_t frames){
    auto start=std::chrono::steady_clock::now();
    soundMixer.render(static_cast<float*>(data),unsigned(frames));
    uint32_t us=uint32_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-start).count());
    auto peak=soundCallbackPeakUs.load(std::memory_order_relaxed);
    while(us>peak&&!soundCallbackPeakUs.compare_exchange_weak(peak,us,std::memory_order_relaxed)){}
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}
// Output buffer: 40 ms, grown to 100 ms after reported underruns. Two bursts
// (4-10 ms on MediaTek, Exynos and Unisoc low-latency streams) were all a
// render or guest-lock hiccup needed to break the sound on busy low-end
// phones, and those drivers report no xruns, so the old grow-on-xrun rule
// never fired. A racing game does not need lower latency than this.
constexpr int32_t soundTargetMs=40,soundMaximumMs=100;
AAudioStream* openSoundStream(aaudio_performance_mode_t mode){
    AAudioStreamBuilder* builder=nullptr;
    if(AAudio_createStreamBuilder(&builder)!=AAUDIO_OK)return nullptr;
    AAudioStreamBuilder_setDirection(builder,AAUDIO_DIRECTION_OUTPUT);
    AAudioStreamBuilder_setFormat(builder,AAUDIO_FORMAT_PCM_FLOAT);
    AAudioStreamBuilder_setChannelCount(builder,2);
    AAudioStreamBuilder_setSharingMode(builder,AAUDIO_SHARING_MODE_SHARED);
    AAudioStreamBuilder_setPerformanceMode(builder,mode);
    AAudioStreamBuilder_setBufferCapacityInFrames(builder,48000*soundMaximumMs/1000);
    AAudioStreamBuilder_setDataCallback(builder,soundCallback,nullptr);
    AAudioStream* stream=nullptr;
    auto status=AAudioStreamBuilder_openStream(builder,&stream);AAudioStreamBuilder_delete(builder);
    if(status!=AAUDIO_OK)NFS_RUNTIME_LOG(ANDROID_LOG_WARN,"BLUR","AAudio open (performance mode %d) failed: %s",int(mode),AAudio_convertResultToText(status));
    return status==AAUDIO_OK?stream:nullptr;
}
int32_t soundFrames(int32_t milliseconds){
    int32_t frames=int32_t(soundMixer.rate)*milliseconds/1000,burst=AAudioStream_getFramesPerBurst(soundStream);
    if(burst>0)frames=(frames+burst-1)/burst*burst;
    return std::min(frames,AAudioStream_getBufferCapacityInFrames(soundStream));
}
bool startSoundStream(){
    if(soundStream)return true;
    soundStream=openSoundStream(AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
    // Some MediaTek low-latency streams cap the buffer at two bursts (512 frames).
    if(soundStream&&AAudioStream_getBufferCapacityInFrames(soundStream)<AAudioStream_getSampleRate(soundStream)*soundTargetMs/1000){
        if(AAudioStream* fallback=openSoundStream(AAUDIO_PERFORMANCE_MODE_NONE)){AAudioStream_close(soundStream);soundStream=fallback;}
    }
    if(!soundStream)soundStream=openSoundStream(AAUDIO_PERFORMANCE_MODE_NONE);
    if(!soundStream)return false;
    soundMixer.rate=unsigned(AAudioStream_getSampleRate(soundStream));
    AAudioStream_setBufferSizeInFrames(soundStream,soundFrames(soundTargetMs));
    soundLastXruns=0;soundCallbackPeakUs=0;
    auto status=AAudioStream_requestStart(soundStream);
    if(status!=AAUDIO_OK){NFS_RUNTIME_LOG(ANDROID_LOG_WARN,"BLUR","AAudio start failed: %s",AAudio_convertResultToText(status));AAudioStream_close(soundStream);soundStream=nullptr;return false;}
    NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","AAudio stereo float stream started: %u Hz",soundMixer.rate);return true;
}
// Called on the guest thread after Present, never from the real-time callback.
// Grow only after an actual underrun, one burst at a time, bounded by capacity.
void serviceGuestSound(){
    if(!soundStream)return;
    int32_t xruns=AAudioStream_getXRunCount(soundStream),burst=AAudioStream_getFramesPerBurst(soundStream);
    int32_t size=AAudioStream_getBufferSizeInFrames(soundStream),capacity=AAudioStream_getBufferCapacityInFrames(soundStream);
    if(xruns>soundLastXruns&&burst>0&&size<soundFrames(soundMaximumMs))
        AAudioStream_setBufferSizeInFrames(soundStream,std::min(size+burst,soundFrames(soundMaximumMs)));
    if(xruns>=0)soundLastXruns=xruns;
    uint64_t clipped;float peak;unsigned active=0;double publishGapMs=0,ringMs=0;
    {std::lock_guard<std::mutex> lock(soundMixer.mutex);
        clipped=soundMixer.clippedSamples;peak=soundMixer.peakAmplitude;
        soundMixer.clippedSamples=0;soundMixer.peakAmplitude=0;
        for(const auto& voice:soundMixer.voices)if(voice&&voice->playing)++active;
        for(auto& item:soundObjects){auto& object=item.second;auto& voice=object.voice;
            if(voice&&voice->playing&&voice->loop){
                publishGapMs=std::max(publishGapMs,double(object.maxPublishGap.count())/1000);
                ringMs=std::max(ringMs,1000.0*voice->samples.size()/voice->block()/voice->frequency);
            }
            object.maxPublishGap={};}}
    NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","Audio producer: maxPublishGap=%.2f ms ring=%.2f ms",publishGapMs,ringMs);
    // Blur's DSP thread (0x00560000) counts its mixed blocks at 0x0113FBD8.
    static uint32_t lastBlocks=0;static auto lastBlocksAt=std::chrono::steady_clock::now();
    uint32_t blocks=memory&&memory->readable(0x0113FBD8u,4)?read32(0x0113FBD8u):0;auto blocksAt=std::chrono::steady_clock::now();
    double blockRate=(blocks-lastBlocks)/std::max(1e-3,std::chrono::duration<double>(blocksAt-lastBlocksAt).count());lastBlocks=blocks;lastBlocksAt=blocksAt;
    NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","Audio mix: active=%u peak=%.4f clipped=%llu dspBlocks=%.0f/s",active,double(peak),static_cast<unsigned long long>(clipped),blockRate);
    NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","Audio health: xruns=%d buffer=%d/%d burst=%d rate=%u callbackPeak=%u us mode=%d",
        xruns,AAudioStream_getBufferSizeInFrames(soundStream),capacity,burst,soundMixer.rate,
        soundCallbackPeakUs.exchange(0,std::memory_order_relaxed),int(AAudioStream_getPerformanceMode(soundStream)));
}
#else
void serviceGuestSound(){}
bool startSoundStream(){return true;} // Host tests inspect the mixer; no physical audio output.
#endif
void shutdownGuestSound(){
#ifdef __ANDROID__
    if(soundStream){AAudioStream_requestStop(soundStream);AAudioStream_close(soundStream);soundStream=nullptr;}
#endif
    for(auto& item:soundObjects){auto& object=item.second;if(object.voice)soundMixer.remove(object.voice);
        if(object.guestSamples)heaps->free(GuestHeaps::process,object.guestSamples);
        heaps->free(GuestHeaps::process,object.table);heaps->free(GuestHeaps::process,item.first);}
    soundObjects.clear();
}
uint32_t createSoundObject(uint32_t kind,uint32_t flags=0){
    uint32_t address=allocate(4),table=allocate(24*4);
    for(uint32_t slot=0;slot<24;++slot)write32(table+4*slot,soundMethodBase+kind*0x1000+slot*16);
    write32(address,table);soundObjects.emplace(address,SoundObject{kind,table,1,flags});return address;
}
uint16_t soundRead16(uint32_t address){uint16_t value;std::memcpy(&value,ptr(address,2),2);return value;}
bool soundFormat(uint32_t address,PcmVoice& voice){
    if(!address)return false;unsigned channels=soundRead16(address+2),rate=read32(address+4),bits=soundRead16(address+14);
    unsigned tag=soundRead16(address);
    // WAVE_FORMAT_EXTENSIBLE (Blur's buffers): PCM when its SubFormat is
    // KSDATAFORMAT_SUBTYPE_PCM {00000001-0000-0010-8000-00AA00389B71} and every
    // bit of the container is valid.
    if(tag==0xfffe){
        static const uint8_t pcm[16]={0x01,0,0,0,0,0,0x10,0,0x80,0,0,0xaa,0,0x38,0x9b,0x71};
        if(soundRead16(address+16)<22||std::memcmp(ptr(address+24,16),pcm,16)||soundRead16(address+18)!=bits)return false;
        tag=1;
    }
    if(tag!=1||(channels!=1&&channels!=2)||(bits!=8&&bits!=16)||rate<100||rate>200000)return false;
    if(soundRead16(address+12)!=channels*(bits/8)||read32(address+8)!=rate*channels*(bits/8))return false;
    voice.channels=channels;voice.rate=voice.frequency=rate;voice.bits=bits;return true;
}
void directSoundCreate(){
    {static unsigned logged=0;if(++logged<=8)NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","DirectSoundCreate(guid %08x, out %08x, outer %08x) from %08x",arg(0),arg(1),arg(2),g_cur_func);}
    if(!arg(1)){ret(0x80004003,3);return;}write32(arg(1),0);
    if(arg(2)){ret(0x80040110,3);return;}
    // Only the default playback device is exposed. It may be named by a null
    // GUID, GUID_NULL, or the DSDEVID_DefaultPlayback / DefaultVoicePlayback
    // aliases {DEF00000/DEF00002-9C6D-47ED-AAF1-4DDA8F2B5C03} (Blur passes one).
    if(uint32_t guid=arg(0)){
        static const uint8_t tail[12]={0x6d,0x9c,0xed,0x47,0xaa,0xf1,0x4d,0xda,0x8f,0x2b,0x5c,0x03};
        const uint8_t* g=static_cast<const uint8_t*>(ptr(guid,16));
        uint32_t data1=read32(guid);bool zero=std::all_of(g,g+16,[](uint8_t b){return b==0;});
        bool alias=(data1==0xdef00000u||data1==0xdef00002u)&&!std::memcmp(g+4,tail,12);
        if(!zero&&!alias){NFS_RUNTIME_LOG(ANDROID_LOG_WARN,"BLUR","DirectSoundCreate: unknown device GUID %08x",data1);ret(0x88780078,3);return;}
    }
    if(!startSoundStream()){ret(0x88780078,3);return;}
    uint32_t created=createSoundObject(1);write32(arg(1),created);
    NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","DirectSoundCreate -> object %08x",created);ret(0,3);
}
// HRESULT DirectSoundEnumerateA(LPDSENUMCALLBACKA callback, LPVOID context):
// the one playback device, announced as Windows announces the default one.
void directSoundEnumerateA(){
    uint32_t callback=arg(0),context=arg(1);
    if(!callback){ret(0x80070057,2);return;}
    uint32_t description=ansiString("Primary Sound Driver"),module=ansiString("");
    callGuest(callback,{0,description,module,context});
    heaps->free(GuestHeaps::process,description);heaps->free(GuestHeaps::process,module);
    ret(0,2);
}
void soundDispatch(){
    uint32_t kind=(soundToken-soundMethodBase)/0x1000,method=((soundToken-soundMethodBase)%0x1000)/16,self=arg(0);
    auto found=soundObjects.find(self);
    if(found==soundObjects.end()||found->second.kind!=kind)
        throw GuestStop("Invalid DirectSound object: interface kind "+std::to_string(kind)+" method "+std::to_string(method)+" on "+hex(self)+
                        (found==soundObjects.end()?std::string(" (unknown object)"):" (object kind "+std::to_string(found->second.kind)+")")+" from "+hex(g_cur_func));
    auto& object=found->second;
    if(++soundMethodCalls[soundToken]<=3)NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","DirectSound kind=%u method=%u",kind,method);
    if(kind==1&&method<=2){static unsigned logged=0;if(++logged<=30)NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","DirectSound object %08x method %u refs %u from %08x",self,method,object.references,g_cur_func);}
    if(method==0){
        if(!arg(2)){ret(0x80004003,3);return;}write32(arg(2),0);
        const std::array<uint8_t,16> dsGuid={0x83,0xfa,0x9a,0x27,0x81,0x49,0xce,0x11,0xa5,0x21,0,0x20,0xaf,0x0b,0xe5,0x60};
        const std::array<uint8_t,16> bufferGuid={0x85,0xfa,0x9a,0x27,0x81,0x49,0xce,0x11,0xa5,0x21,0,0x20,0xaf,0x0b,0xe5,0x60};
        const std::array<uint8_t,16> unknown={0,0,0,0,0,0,0,0,0xc0,0,0,0,0,0,0,0x46};
        const std::array<uint8_t,16> ds8Guid={0x93,0x7e,0x0a,0xc5,0x95,0xf3,0x34,0x48,0x9e,0xf6,0x7f,0xa9,0x9d,0xe5,0x09,0x66};  // IID_IDirectSound8
        const std::array<uint8_t,16> buffer8Guid={0x49,0xa4,0x25,0x68,0x24,0x75,0x82,0x4d,0x92,0x0f,0x50,0xe3,0x6a,0xb3,0xab,0x1e};  // IID_IDirectSoundBuffer8
        if(!inputGuidEquals(arg(1),kind==1?dsGuid:bufferGuid)&&!inputGuidEquals(arg(1),unknown)&&!(kind==1&&inputGuidEquals(arg(1),ds8Guid))
           &&!(kind==2&&inputGuidEquals(arg(1),buffer8Guid))){
            {static unsigned logged=0;if(++logged<=8)NFS_RUNTIME_LOG(ANDROID_LOG_WARN,"BLUR","DirectSound QueryInterface kind %u for unknown IID %08x",kind,read32(arg(1)));}
            ret(0x80004002,3);return;}
        ++object.references;write32(arg(2),self);ret(0,3);return;
    }
    if(method==1){ret(++object.references,1);return;}
    // The device object outlives its last Release: Blur releases its
    // IDirectSound8 at 0x00544060 and keeps calling it from 0x00683000. On
    // Windows the freed COM object still holds a working vtable, so that
    // use-after-free goes unnoticed; here the object simply stays.
    if(method==2&&kind==1){uint32_t refs=object.references?--object.references:0;ret(refs,1);return;}
    if(method==2){uint32_t refs=--object.references;if(!refs){if(object.voice)soundMixer.remove(object.voice);if(object.guestSamples)heaps->free(GuestHeaps::process,object.guestSamples);heaps->free(GuestHeaps::process,object.table);heaps->free(GuestHeaps::process,self);soundObjects.erase(found);}ret(refs,1);return;}
    if(kind==1){switch(method){
        case 3:{uint32_t desc=arg(1),output=arg(2);if(!output){ret(0x80004003,4);return;}write32(output,0);
            {static unsigned logged=0;if(++logged<=24&&desc){uint32_t fmt=read32(desc+16);
                NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","CreateSoundBuffer size=%u flags=%08x bytes=%u format=%08x tag=%u ch=%u rate=%u bits=%u from %08x",
                    read32(desc),read32(desc+4),read32(desc+8),fmt,fmt?soundRead16(fmt):0,fmt?soundRead16(fmt+2):0,fmt?read32(fmt+4):0,fmt?soundRead16(fmt+14):0,g_cur_func);}}
            if(!desc||(read32(desc)!=20&&read32(desc)!=36)||arg(3)){ret(0x80070057,4);return;}
            uint32_t flags=read32(desc+4),bytes=read32(desc+8),format=read32(desc+16);
            auto voice=std::make_shared<PcmVoice>();
            if(!(flags&1)&&(!soundFormat(format,*voice)||!bytes||bytes>16*1024*1024||bytes%voice->block())){ret(soundBadFormat,4);return;}
            if(flags&0x10){ret(0x8878001e,4);return;} // 3D spatialization is not implemented.
            if(!(flags&1)){voice->samples.resize(bytes,voice->bits==8?128:0);if(!soundMixer.add(voice)){ret(0x8878000a,4);return;}}
            uint32_t buffer=createSoundObject(2,flags);auto& created=soundObjects.at(buffer);created.voice=voice;
            if(!(flags&1)){created.guestSamples=allocate(bytes);std::memcpy(ptr(created.guestSamples,bytes),voice->samples.data(),bytes);}
            write32(output,buffer);ret(0,4);return;}
        case 4:{uint32_t out=arg(1);if(!out||read32(out)!=96){ret(0x80070057,2);return;}std::memset(ptr(out+4,92),0,92);
            // Match the PCM formats and continuous resampling we implement. The old
            // 0x147 omitted PRIMARY16BIT, SECONDARY16BIT and SECONDARYSTEREO.
            // A Windows DirectSound probe reports 0xF1F for the same formats.
            write32(out+4,0xf1f);write32(out+8,100);write32(out+12,200000);write32(out+16,1);ret(0,2);return;}
        // SetCooperativeLevel(hwnd, level). Blur's audio engine (0x00547710) passes
        // hwnd 0 (its window field is still empty then) and
        // shuts itself down when this fails: menus and races were silent.
        // The level only governs focus muting and primary-buffer formats on
        // Windows; the AAudio stream mixes regardless, so any window is taken.
        case 6:{if(arg(2)<1||arg(2)>4){ret(0x80070057,3);return;}
            static unsigned logged=0;if(++logged<=4)NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","DirectSound SetCooperativeLevel hwnd=%08x (%s) level=%u from %08x",
                arg(1),windows.count(arg(1))?"known window":"not a guest window",arg(2),g_cur_func);
            ret(0,3);return;}
        case 8:if(!arg(1)){ret(0x80004003,2);return;}write32(arg(1),4);ret(0,2);return; // Stereo speaker configuration.
        case 7:ret(0,1);return;                                    // Compact
        case 9:ret(0,2);return;                                    // SetSpeakerConfig: the device mixes to stereo
        case 10:ret(0,2);return;                                   // Initialize(guid): already initialized
        case 11:if(!arg(1)){ret(0x80070057,2);return;}write32(arg(1),0);ret(0,2);return;  // VerifyCertification: DS_CERTIFIED
        default:throw GuestStop("DirectSound interface method pending: "+std::to_string(method));
    }}
    auto voice=object.voice;if(!voice)throw GuestStop("DirectSound buffer missing PCM voice");
    switch(method){
    case 3:{uint32_t out=arg(1);if(!out||read32(out)!=20){ret(0x80070057,2);return;}write32(out+4,(object.flags&~4u)|8u);write32(out+8,uint32_t(voice->samples.size()));write32(out+12,0);write32(out+16,0);ret(0,2);return;}
    case 4:{std::lock_guard<std::mutex> lock(soundMixer.mutex);uint32_t bytes=uint32_t(voice->samples.size()),position=uint32_t(voice->position)*voice->block();
        if(arg(1))write32(arg(1),position);if(arg(2))write32(arg(2),bytes?(position+soundMixer.rate/100*voice->block())%bytes:0);ret(0,3);return;}
    case 6:case 7:case 8:case 9:{if(!arg(1)){ret(0x80004003,2);return;}
        std::lock_guard<std::mutex> lock(soundMixer.mutex);write32(arg(1),method==6?object.volume:method==7?object.pan:method==8?voice->frequency:(voice->playing?1u|(voice->loop?4u:0u):0u));ret(0,2);return;}
    case 11:{uint32_t bytes=uint32_t(voice->samples.size()),offset=arg(1),length=arg(2),flags=arg(7);
        if(!bytes||object.locked||flags&~3u||!arg(3)||!arg(4)){ret(0x80070057,8);return;}
        if(flags&1){std::lock_guard<std::mutex> lock(soundMixer.mutex);offset=(uint32_t(voice->position)*voice->block()+soundMixer.rate/100*voice->block())%bytes;}
        if(flags&2){offset=0;length=bytes;}
        if(offset>=bytes||length>bytes){ret(0x80070057,8);return;}uint32_t first=std::min(length,bytes-offset),second=length-first;
        if(second&&(!arg(5)||!arg(6))){ret(0x80070057,8);return;}
        object.locked=true;object.lockOffset=offset;object.lockBytes=length;
        write32(arg(3),object.guestSamples+offset);write32(arg(4),first);if(arg(5))write32(arg(5),second?object.guestSamples:0);if(arg(6))write32(arg(6),second);ret(0,8);return;}
    case 12:{if(arg(1)||arg(2)||arg(3)&~1u){ret(0x80070057,4);return;}std::lock_guard<std::mutex> lock(soundMixer.mutex);voice->loop=arg(3)&1;voice->playing=true;voice->staleFrames=0;ret(0,4);return;}
    case 13:{if(arg(1)>=voice->samples.size()||arg(1)%voice->block()){ret(0x80070057,2);return;}std::lock_guard<std::mutex> lock(soundMixer.mutex);voice->position=arg(1)/voice->block();voice->staleFrames=0;ret(0,2);return;}
    case 14:{if(!(object.flags&1)){ret(0x80070057,2);return;}std::lock_guard<std::mutex> lock(soundMixer.mutex);ret(soundFormat(arg(1),*voice)?0:soundBadFormat,2);return;}
    case 15:case 16:{int32_t value=int32_t(arg(1));if(value < -10000||value>(method==15?0:10000)){ret(0x80070057,2);return;}
        std::lock_guard<std::mutex> lock(soundMixer.mutex);if(method==15)object.volume=arg(1);else object.pan=arg(1);
        float gain=std::pow(10.f,int32_t(object.volume)/2000.f),pan=int32_t(object.pan);
        voice->left=gain*(pan>0?std::pow(10.f,-pan/2000.f):1);voice->right=gain*(pan<0?std::pow(10.f,pan/2000.f):1);ret(0,2);return;}
    case 17:{uint32_t frequency=arg(1)?arg(1):voice->rate;if(frequency<100||frequency>200000){ret(0x80070057,2);return;}std::lock_guard<std::mutex> lock(soundMixer.mutex);voice->frequency=frequency;ret(0,2);return;}
    case 18:{std::lock_guard<std::mutex> lock(soundMixer.mutex);voice->playing=false;ret(0,1);return;}
    case 19:{uint32_t bytes=uint32_t(voice->samples.size()),first=std::min(object.lockBytes,bytes-object.lockOffset),second=object.lockBytes-first;
        if(!object.locked||arg(1)!=object.guestSamples+object.lockOffset||arg(2)!=first||arg(3)!=(second?object.guestSamples:0)||arg(4)!=second){ret(0x80070057,5);return;}
        // Publish only what the guest locked. Copying the whole ring under the
        // mixer lock made every Unlock stall the AAudio callback and could
        // overwrite samples still being played with a stale copy.
        {std::lock_guard<std::mutex> lock(soundMixer.mutex);
            std::memcpy(voice->samples.data()+object.lockOffset,ptr(object.guestSamples+object.lockOffset,first),first);
            if(second)std::memcpy(voice->samples.data(),ptr(object.guestSamples,second),second);
            voice->published();}
        auto published=std::chrono::steady_clock::now();
        if(object.lastPublish!=std::chrono::steady_clock::time_point{})object.maxPublishGap=std::max(object.maxPublishGap,
            std::chrono::duration_cast<std::chrono::microseconds>(published-object.lastPublish));
        object.lastPublish=published;
        object.locked=false;ret(0,5);return;}
    case 20:ret(0,1);return; // Software-owned buffers cannot be lost by the driver.
    default:throw GuestStop("DirectSound buffer method pending: "+std::to_string(method));
    }
}
