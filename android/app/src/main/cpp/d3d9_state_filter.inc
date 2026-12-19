// State the guest sets again with the value it already has. Blur sets sampler,
// render and texture state for every draw (~14k D3D9 calls a race frame, a
// third of its render thread), and most of it is unchanged. D3D9 ignores such
// a call; here it returns before the D3D9 lock and DXVK's own.
//
// Only the guest thread that set the state may skip a call: what it last set
// is what the device has. Another thread setting state takes it over with
// nothing known. Anything that changes state by other means (a state block, a
// reset, a new device, SetFVF, the Draw*UP calls) forgets what it may touch.
// A released object's address may be handed out again, so retiring one forgets
// it too. Writes happen under the D3D9 lock.
namespace stateFilter{
constexpr uint64_t unknown=~0ull;
enum:uint32_t{render=0,sampler=256,texture=512,stream=528,vertexShader=576,pixelShader,declaration,indices,slots};
std::atomic<uint64_t> known[slots];
std::atomic<const void*> owner{nullptr};
bool recording=false;   // between BeginStateBlock and EndStateBlock sets do not reach the device
struct Constants{uint32_t values[256][4];bool known[256];};Constants constants[2];   // vertex, pixel
uint64_t skipped=0;
bool is(uint32_t slot,uint32_t value){return known[slot].load(std::memory_order_relaxed)==value;}
void set(uint32_t slot,uint64_t value){known[slot].store(value,std::memory_order_relaxed);}
void forgetAll(){for(auto& slot:known)slot.store(unknown,std::memory_order_relaxed);for(auto& stage:constants)std::memset(stage.known,0,sizeof stage.known);}
void forgetObject(uint32_t address){for(uint32_t slot=texture;slot<slots;++slot)if(is(slot,address))set(slot,unknown);}
// The method numbers of IDirect3DDevice9.
enum:uint32_t{Reset=16,SetRenderState=57,CreateStateBlock=59,BeginStateBlock=60,EndStateBlock=61,SetTexture=65,SetSamplerState=69,DrawPrimitiveUP=83,DrawIndexedPrimitiveUP=84,
    SetVertexDeclaration=87,SetFVF=89,SetVertexShader=92,SetVertexShaderConstantF=94,SetStreamSource=100,SetIndices=104,SetPixelShader=107,SetPixelShaderConstantF=109};
constexpr uint32_t registers[2]={256,224};
// Does the call set what is already set? Gives its argument count if so.
bool redundant(uint32_t method,const uint32_t* args,uint32_t& count){
    switch(method){
    case SetRenderState:count=3;return args[1]<256&&is(render+args[1],args[2]);
    case SetSamplerState:count=4;return args[1]<16&&args[2]<16&&is(sampler+args[1]*16+args[2],args[3]);
    case SetTexture:count=3;return args[1]<16&&is(texture+args[1],args[2]);
    case SetStreamSource:{count=5;if(args[1]>=16)return false;const uint32_t slot=stream+args[1]*3;return is(slot,args[2])&&is(slot+1,args[3])&&is(slot+2,args[4]);}
    case SetVertexShader:count=2;return is(vertexShader,args[1]);
    case SetPixelShader:count=2;return is(pixelShader,args[1]);
    case SetVertexDeclaration:count=2;return is(declaration,args[1]);
    case SetIndices:count=2;return is(indices,args[1]);
    case SetVertexShaderConstantF:case SetPixelShaderConstantF:{
        count=4;const unsigned stage=method==SetPixelShaderConstantF;const uint32_t first=args[1],size=args[3];auto& c=constants[stage];
        if(!args[2]||!size||first>=registers[stage]||size>registers[stage]-first)return false;
        for(uint32_t i=0;i<size;++i)if(!c.known[first+i])return false;
        return !std::memcmp(c.values[first],pointer(args[2]),size*16);}
    default:return false;
    }
}
void note(const void* thread,uint32_t kind,uint32_t method,const uint32_t* args,uint32_t result){
    if((kind==11&&method>2)||(kind==1&&method==16)){recording=false;forgetAll();return;}   // a state block applied, a new device
    if(kind!=2)return;
    switch(method){
    case Reset:case CreateStateBlock:recording=false;forgetAll();return;
    case BeginStateBlock:recording=true;forgetAll();return;
    case EndStateBlock:recording=false;forgetAll();return;
    case DrawPrimitiveUP:case DrawIndexedPrimitiveUP:for(uint32_t i=0;i<3;++i)set(stream+i,unknown);set(indices,unknown);return;
    case SetFVF:set(declaration,unknown);return;
    case SetRenderState:case SetSamplerState:case SetTexture:case SetStreamSource:case SetVertexShader:case SetPixelShader:case SetVertexDeclaration:case SetIndices:
    case SetVertexShaderConstantF:case SetPixelShaderConstantF:break;
    default:return;
    }
    if(recording)return;
    if(owner.load(std::memory_order_relaxed)!=thread){owner.store(nullptr);forgetAll();owner.store(thread);}
    const bool ok=int32_t(result)>=0;
    switch(method){
    case SetRenderState:if(args[1]<256)set(render+args[1],ok?args[2]:unknown);break;
    case SetSamplerState:if(args[1]<16&&args[2]<16)set(sampler+args[1]*16+args[2],ok?args[3]:unknown);break;
    case SetTexture:if(args[1]<16)set(texture+args[1],ok?args[2]:unknown);break;
    case SetStreamSource:if(args[1]<16)for(uint32_t i=0;i<3;++i)set(stream+args[1]*3+i,ok&&args[2]?args[2+i]:unknown);break;
    case SetVertexShader:set(vertexShader,ok?args[1]:unknown);break;
    case SetPixelShader:set(pixelShader,ok?args[1]:unknown);break;
    case SetVertexDeclaration:set(declaration,ok?args[1]:unknown);break;
    case SetIndices:set(indices,ok?args[1]:unknown);break;
    default:{
        const unsigned stage=method==SetPixelShaderConstantF;const uint32_t first=args[1];auto& c=constants[stage];
        if(!args[2]||first>=registers[stage])return;const uint32_t size=std::min(args[3],registers[stage]-first);
        if(ok)std::memcpy(c.values[first],pointer(args[2]),size*16);std::memset(c.known+first,ok,size);}
    }
}
}
