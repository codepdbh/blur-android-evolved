// advapi32 entries Blur.exe uses: CryptoAPI hashing (MD5 / SHA-1) and random
// bytes, the event log, the user name. Included inside the runtime namespace.

// ---- MD5 (RFC 1321) and SHA-1 (FIPS 180-1), streaming ----
struct GuestHash {
    uint32_t alg=0;           // CALG_MD5 0x8003, CALG_SHA1 0x8004
    uint32_t h[5]{};
    uint64_t length=0;        // bytes hashed
    unsigned char block[64]{};
    uint32_t used=0;
    bool finished=false;
    unsigned char digest[20]{};
};
static inline uint32_t rol(uint32_t v,int n){return (v<<n)|(v>>(32-n));}
static void md5Block(uint32_t* h,const unsigned char* p){
    static const uint32_t K[64]={
        0xd76aa478,0xe8c7b756,0x242070db,0xc1bdceee,0xf57c0faf,0x4787c62a,0xa8304613,0xfd469501,
        0x698098d8,0x8b44f7af,0xffff5bb1,0x895cd7be,0x6b901122,0xfd987193,0xa679438e,0x49b40821,
        0xf61e2562,0xc040b340,0x265e5a51,0xe9b6c7aa,0xd62f105d,0x02441453,0xd8a1e681,0xe7d3fbc8,
        0x21e1cde6,0xc33707d6,0xf4d50d87,0x455a14ed,0xa9e3e905,0xfcefa3f8,0x676f02d9,0x8d2a4c8a,
        0xfffa3942,0x8771f681,0x6d9d6122,0xfde5380c,0xa4beea44,0x4bdecfa9,0xf6bb4b60,0xbebfbc70,
        0x289b7ec6,0xeaa127fa,0xd4ef3085,0x04881d05,0xd9d4d039,0xe6db99e5,0x1fa27cf8,0xc4ac5665,
        0xf4292244,0x432aff97,0xab9423a7,0xfc93a039,0x655b59c3,0x8f0ccc92,0xffeff47d,0x85845dd1,
        0x6fa87e4f,0xfe2ce6e0,0xa3014314,0x4e0811a1,0xf7537e82,0xbd3af235,0x2ad7d2bb,0xeb86d391};
    static const int S[64]={7,12,17,22,7,12,17,22,7,12,17,22,7,12,17,22,5,9,14,20,5,9,14,20,5,9,14,20,5,9,14,20,
        4,11,16,23,4,11,16,23,4,11,16,23,4,11,16,23,6,10,15,21,6,10,15,21,6,10,15,21,6,10,15,21};
    uint32_t m[16];for(int i=0;i<16;++i)m[i]=uint32_t(p[i*4])|uint32_t(p[i*4+1])<<8|uint32_t(p[i*4+2])<<16|uint32_t(p[i*4+3])<<24;
    uint32_t a=h[0],b=h[1],c=h[2],d=h[3];
    for(int i=0;i<64;++i){
        uint32_t f;int g;
        if(i<16){f=(b&c)|(~b&d);g=i;}else if(i<32){f=(d&b)|(~d&c);g=(5*i+1)%16;}
        else if(i<48){f=b^c^d;g=(3*i+5)%16;}else{f=c^(b|~d);g=(7*i)%16;}
        uint32_t t=d;d=c;c=b;b=b+rol(a+f+K[i]+m[g],S[i]);a=t;
    }
    h[0]+=a;h[1]+=b;h[2]+=c;h[3]+=d;
}
static void sha1Block(uint32_t* h,const unsigned char* p){
    uint32_t w[80];
    for(int i=0;i<16;++i)w[i]=uint32_t(p[i*4])<<24|uint32_t(p[i*4+1])<<16|uint32_t(p[i*4+2])<<8|uint32_t(p[i*4+3]);
    for(int i=16;i<80;++i)w[i]=rol(w[i-3]^w[i-8]^w[i-14]^w[i-16],1);
    uint32_t a=h[0],b=h[1],c=h[2],d=h[3],e=h[4];
    for(int i=0;i<80;++i){
        uint32_t f,k;
        if(i<20){f=(b&c)|(~b&d);k=0x5a827999;}else if(i<40){f=b^c^d;k=0x6ed9eba1;}
        else if(i<60){f=(b&c)|(b&d)|(c&d);k=0x8f1bbcdc;}else{f=b^c^d;k=0xca62c1d6;}
        uint32_t t=rol(a,5)+f+e+k+w[i];e=d;d=c;c=rol(b,30);b=a;a=t;
    }
    h[0]+=a;h[1]+=b;h[2]+=c;h[3]+=d;h[4]+=e;
}
static void hashInit(GuestHash& g){
    g.h[0]=0x67452301;g.h[1]=0xefcdab89;g.h[2]=0x98badcfe;g.h[3]=0x10325476;g.h[4]=0xc3d2e1f0;
    g.length=0;g.used=0;g.finished=false;
}
static void hashBlock(GuestHash& g){if(g.alg==0x8003)md5Block(g.h,g.block);else sha1Block(g.h,g.block);}
static void hashUpdate(GuestHash& g,const unsigned char* data,uint32_t n){
    g.length+=n;
    while(n){uint32_t take=std::min(n,64-g.used);std::memcpy(g.block+g.used,data,take);g.used+=take;data+=take;n-=take;
        if(g.used==64){hashBlock(g);g.used=0;}}
}
static void hashFinish(GuestHash& g){
    if(g.finished)return;
    uint64_t bits=g.length*8;unsigned char pad=0x80;
    uint64_t length=g.length;hashUpdate(g,&pad,1);unsigned char zero=0;
    while(g.used!=56)hashUpdate(g,&zero,1);
    unsigned char len[8];
    for(int i=0;i<8;++i)len[i]=g.alg==0x8003?uint8_t(bits>>(8*i)):uint8_t(bits>>(56-8*i));
    hashUpdate(g,len,8);g.length=length;
    if(g.alg==0x8003)for(int i=0;i<4;++i)for(int j=0;j<4;++j)g.digest[i*4+j]=uint8_t(g.h[i]>>(8*j));
    else for(int i=0;i<5;++i)for(int j=0;j<4;++j)g.digest[i*4+j]=uint8_t(g.h[i]>>(24-8*j));
    g.finished=true;
}
std::map<uint32_t,GuestHash> guestHashes;
uint32_t nextCryptHandle=0x5c000010;

// BOOL CryptAcquireContextA(phProv, container, provider, type, flags)
void cryptAcquireContextA(){write32(arg(0),0x5c000004);ret(1,5);}
void cryptReleaseContext(){ret(1,2);}
// BOOL CryptGenRandom(hProv, length, buffer)
void cryptGenRandom(){
    uint32_t n=arg(1),out=arg(2);
    std::random_device rd;for(uint32_t i=0;i<n;++i)*static_cast<unsigned char*>(ptr(out+i,1))=uint8_t(rd());
    ret(1,3);
}
// BOOL CryptCreateHash(hProv, algid, hKey, flags, phHash)
void cryptCreateHash(){
    uint32_t alg=arg(1);
    if(alg!=0x8003&&alg!=0x8004){
        NFS_RUNTIME_LOG(ANDROID_LOG_WARN,"BLUR","CryptCreateHash: algorithm %08x not provided",alg);
        lastError=0x80090008u;ret(0,5);return;   // NTE_BAD_ALGID
    }
    uint32_t handle=nextCryptHandle+=4;GuestHash g;g.alg=alg;hashInit(g);guestHashes[handle]=g;
    write32(arg(4),handle);ret(1,5);
}
// BOOL CryptHashData(hHash, data, length, flags)
void cryptHashData(){
    auto found=guestHashes.find(arg(0));if(found==guestHashes.end()){lastError=6;ret(0,4);return;}
    if(found->second.finished){lastError=0x80090007u;ret(0,4);return;}   // NTE_BAD_HASH_STATE
    uint32_t n=arg(2);if(n)hashUpdate(found->second,static_cast<const unsigned char*>(ptr(arg(1),n)),n);
    ret(1,4);
}
// BOOL CryptGetHashParam(hHash, param, data, pLength, flags)
void cryptGetHashParam(){
    auto found=guestHashes.find(arg(0));if(found==guestHashes.end()){lastError=6;ret(0,5);return;}
    auto& g=found->second;uint32_t param=arg(1),out=arg(2),plen=arg(3);
    uint32_t size=g.alg==0x8003?16:20;
    if(param==4||param==1){   // HP_HASHSIZE / HP_ALGID: a DWORD
        uint32_t value=param==4?size:g.alg;
        if(!out){write32(plen,4);ret(1,5);return;}
        if(read32(plen)<4){write32(plen,4);lastError=234;ret(0,5);return;}
        write32(out,value);write32(plen,4);ret(1,5);return;
    }
    if(param!=2){lastError=0x80090009u;ret(0,5);return;}   // NTE_BAD_TYPE
    if(!out){write32(plen,size);ret(1,5);return;}
    if(read32(plen)<size){write32(plen,size);lastError=234;ret(0,5);return;}   // ERROR_MORE_DATA
    hashFinish(g);std::memcpy(ptr(out,size),g.digest,size);write32(plen,size);ret(1,5);
}
void cryptDestroyHash(){ret(guestHashes.erase(arg(0))?1:0,1);}

// ---- event log: accepted and copied to the game log ----
void registerEventSourceA(){ret(0x5e000004,2);}
void deregisterEventSource(){ret(1,1);}
// BOOL ReportEventA(h, type, category, id, sid, numStrings, dataSize, strings, data)
void reportEventA(){
    uint32_t count=arg(5)&0xffff,strings=arg(7);std::string text;
    for(uint32_t i=0;i<count&&i<8;++i){uint32_t s=read32(strings+i*4);if(s){if(!text.empty())text+=" | ";text+=guestString(s);}}
    NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","Guest event log (type %u id %u): %s",arg(1)&0xffff,arg(3),text.c_str());
    ret(1,9);
}
// BOOL GetUserNameA(buffer, pSize): the player of this device.
void getUserNameA(){
    const std::string name="Player";uint32_t out=arg(0),psize=arg(1);uint32_t cap=read32(psize);
    if(cap<=name.size()){write32(psize,uint32_t(name.size()+1));lastError=122;ret(0,2);return;}
    std::memcpy(ptr(out,name.size()+1),name.c_str(),name.size()+1);write32(psize,uint32_t(name.size()+1));ret(1,2);
}

const std::map<std::string,recomp_func_t> blurAdvapiFunctions={
    {"CryptAcquireContextA",cryptAcquireContextA},{"CryptReleaseContext",cryptReleaseContext},
    {"CryptGenRandom",cryptGenRandom},{"CryptCreateHash",cryptCreateHash},{"CryptHashData",cryptHashData},
    {"CryptGetHashParam",cryptGetHashParam},{"CryptDestroyHash",cryptDestroyHash},
    {"RegisterEventSourceA",registerEventSourceA},{"DeregisterEventSource",deregisterEventSource},
    {"ReportEventA",reportEventA},{"GetUserNameA",getUserNameA},
};
