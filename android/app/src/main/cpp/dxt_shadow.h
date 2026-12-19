#pragma once
#include "dxt_decode.h"
#include <atomic>
#include <cstdint>
#include <fcntl.h>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <unistd.h>
#include <vector>
#include <algorithm>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <thread>
#include <unordered_map>
#include <sys/prctl.h>
#include <sys/resource.h>
// Host bytes held by the compressed copies below, in memory and in the file.
inline std::atomic<uint64_t> compressedShadowBytes{0},compressedShadowFileBytes{0};

// The compressed copies of CPU-decoded DXT levels live in an unlinked file in
// the app's cache: Blur locks the levels of a track's textures again while it
// streams the track in, and reads them back (those relocks write nothing), but
// a race's copies alone (hundreds of MB) outgrow a 4 GB phone. File pages are
// clean once written back, so the system reclaims them without swapping.
class ShadowStore {
    int fd_=-1;uint64_t end_=0;std::map<uint32_t,std::vector<uint64_t>> free_;std::mutex mutex_;
    // Writes go to a background thread: a loading screen writes hundreds of
    // levels, and on a 4 GB phone each pwrite can stall in memory reclaim,
    // which used to happen under the D3D9 lock. A level still queued is read
    // from the queue; slot releases queue behind the writes, so a freed slot
    // is never reused while an older write to it is pending.
    struct Job {uint64_t offset;uint32_t size;std::shared_ptr<std::vector<uint8_t>> bytes;};
    std::deque<Job> jobs_;std::unordered_map<uint64_t,std::shared_ptr<std::vector<uint8_t>>> pending_;
    std::condition_variable wake_,drained_;uint64_t queuedBytes_=0;bool writer_=false;
    static constexpr uint64_t maxQueuedBytes=48ull<<20;
    void writerLoop(){
        setpriority(PRIO_PROCESS,0,10);prctl(PR_SET_NAME,"dxt-writer",0,0,0);
        std::unique_lock<std::mutex> lock(mutex_);
        for(;;){
            wake_.wait(lock,[&]{return !jobs_.empty();});
            Job job=std::move(jobs_.front());jobs_.pop_front();
            if(!job.bytes){free_[job.size].push_back(job.offset);continue;}
            lock.unlock();bool ok=writeNow(job.offset,job.bytes->data(),job.bytes->size());lock.lock();
            queuedBytes_-=job.bytes->size();drained_.notify_all();
            // On failure the bytes stay in pending_ and keep serving reads.
            auto it=pending_.find(job.offset);if(ok&&it!=pending_.end()&&it->second==job.bytes)pending_.erase(it);
        }
    }
    bool writeNow(uint64_t offset,const uint8_t* data,size_t size){
        for(size_t done=0;done<size;){ssize_t n=pwrite(fd_,data+done,size-done,off_t(offset+done));if(n<=0)return false;done+=size_t(n);}return true;
    }
    void push(Job job,std::unique_lock<std::mutex>& lock){
        if(!writer_){writer_=true;std::thread([this]{writerLoop();}).detach();}
        if(job.bytes){drained_.wait(lock,[&]{return queuedBytes_<maxQueuedBytes;});queuedBytes_+=job.bytes->size();pending_[job.offset]=job.bytes;}
        jobs_.push_back(std::move(job));wake_.notify_one();
    }
public:
    void open(const std::string& directory){
        std::lock_guard<std::mutex> lock(mutex_);if(fd_>=0)return;
        std::string path=directory+"/dxt-levels.bin";
        fd_=::open(path.c_str(),O_RDWR|O_CREAT|O_TRUNC|O_CLOEXEC,0600);
        if(fd_>=0)unlink(path.c_str());   // gone with the process
    }
    bool ready(){std::lock_guard<std::mutex> lock(mutex_);return fd_>=0;}
    uint64_t allocate(uint32_t size){
        std::lock_guard<std::mutex> lock(mutex_);auto& list=free_[size];
        if(!list.empty()){uint64_t offset=list.back();list.pop_back();return offset;}
        uint64_t offset=end_;end_+=size;compressedShadowFileBytes=end_;return offset;
    }
    void release(uint64_t offset,uint32_t size){std::unique_lock<std::mutex> lock(mutex_);push(Job{offset,size,nullptr},lock);}
    // Takes the bytes; the caller's vector is left empty.
    void write(uint64_t offset,std::vector<uint8_t>&& data){
        auto bytes=std::make_shared<std::vector<uint8_t>>(std::move(data));
        std::unique_lock<std::mutex> lock(mutex_);push(Job{offset,uint32_t(bytes->size()),bytes},lock);
    }
    bool read(uint64_t offset,uint8_t* data,size_t size){
        {std::lock_guard<std::mutex> lock(mutex_);auto it=pending_.find(offset);
         if(it!=pending_.end()){if(it->second->size()!=size)return false;std::memcpy(data,it->second->data(),size);return true;}}
        for(size_t done=0;done<size;){ssize_t n=pread(fd_,data+done,size-done,off_t(offset+done));if(n<=0)return false;done+=size_t(n);}return true;
    }
};
inline ShadowStore shadowStore;

struct CompressedTexture {
    static constexpr uint64_t none=~uint64_t{0};
    uint32_t format,width,height,levels,faces;
    // Texture detail below full: the native (decoded) texture omits the `skip`
    // largest levels, so guest level L is native level L-skip and levels under
    // `skip` exist only as these compressed copies. The guest still sees the
    // original size and level count.
    uint32_t skip=0;
    bool dropped(uint32_t level)const{return level<skip;}
    uint32_t nativeLevel(uint32_t level)const{return level<skip?0:level-skip;}
    // A level's bytes are in memory only while it is locked (always, when the
    // cache file is unavailable); stored[] is its place in the file.
    std::vector<std::vector<uint8_t>> data;
    std::vector<uint64_t> stored;
    CompressedTexture(uint32_t format_,uint32_t width_,uint32_t height_,uint32_t levels_,uint32_t faces_)
        :format(format_),width(width_),height(height_),levels(levels_),faces(faces_),data(levels_*faces_),stored(levels_*faces_,none){
        if(!levels||levels>32||!faces||faces>6)throw std::invalid_argument("Invalid compressed texture layout");
    }
    ~CompressedTexture(){
        for(const auto& level:data)compressedShadowBytes-=level.size();
        for(uint32_t index=0;index<stored.size();++index)if(stored[index]!=none)shadowStore.release(stored[index],levelBytes(index%levels));
    }
    CompressedTexture(const CompressedTexture&)=delete;CompressedTexture& operator=(const CompressedTexture&)=delete;
    uint32_t mode()const{return format==0x31545844?1:format==0x32545844||format==0x33545844?3:5;}
    uint32_t blockBytes()const{return mode()==1?8:16;}
    uint32_t mipWidth(uint32_t level)const{return std::max(1u,width>>level);}
    uint32_t mipHeight(uint32_t level)const{return std::max(1u,height>>level);}
    uint32_t pitch(uint32_t level)const{return ((mipWidth(level)+3)/4)*blockBytes();}
    uint32_t levelBytes(uint32_t level)const{return pitch(level)*((mipHeight(level)+3)/4);}
    std::vector<uint8_t>& bytes(uint32_t face,uint32_t level){return data.at(face*levels+level);}
    // Bring a level into memory for a lock: its stored bytes, or zeros if the
    // game never wrote it.
    void acquire(uint32_t face,uint32_t level){
        auto& raw=bytes(face,level);if(!raw.empty())return;
        raw.resize(levelBytes(level));compressedShadowBytes+=raw.size();
        uint64_t offset=stored.at(face*levels+level);
        if(offset!=none&&!shadowStore.read(offset,raw.data(),raw.size()))throw std::runtime_error("DXT level cache read failed");
    }
    // After the unlock: write a new or changed level to the file and drop it
    // from memory.
    void release(uint32_t face,uint32_t level,bool changed){
        if(!shadowStore.ready())return;
        auto& raw=bytes(face,level);if(raw.empty())return;
        uint64_t& offset=stored.at(face*levels+level);
        if(changed||offset==none){
            if(offset==none)offset=shadowStore.allocate(uint32_t(raw.size()));
            compressedShadowBytes-=raw.size();shadowStore.write(offset,std::move(raw));
            std::vector<uint8_t>().swap(raw);return;
        }
        compressedShadowBytes-=raw.size();std::vector<uint8_t>().swap(raw);
    }
};
struct CompressedView {std::shared_ptr<CompressedTexture> texture;uint32_t level=0,face=0;};
