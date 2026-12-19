#pragma once
#include <cstdint>
struct ANativeWindow;
void configureD3D9Bridge(void* guestBase,uint32_t (*allocator)(uint32_t),void (*deallocator)(uint32_t));
void shutdownD3D9Bridge();
void setD3D9HostWindow(ANativeWindow* window);
void setD3D9RenderSize(unsigned width,unsigned height);
// Launcher compatibility options; call before the game creates its device.
void setD3D9Compatibility(bool cpuTextures,unsigned backBuffers);
// Launcher texture detail: largest levels (0-2) CPU-decoded DXT textures leave out.
void setD3D9TextureDetail(unsigned skip);
/** Host bytes of the compressed copies kept for CPU-decoded DXT textures. */
uint64_t d3d9CompressedShadowBytes();
/** Bytes of those copies kept in the cache file instead. */
uint64_t d3d9CompressedShadowFileBytes();
/** Directory (the app's cache) for the file that holds those copies. */
void setD3D9CacheDirectory(const char* directory);
bool d3d9RequestsSurface();
void acknowledgeD3D9Surface(bool available);
uint32_t createGuestD3D9(uint32_t sdk);
// Both take the calling guest thread's identity (its recomp_cpu).
uint32_t dispatchGuestD3D9(const void* thread,uint32_t token,const uint32_t* args,uint32_t* argumentCount);
/** A state call that sets what the device already has (d3d9_state_filter.inc): needs no lock. */
bool d3d9StateUnchanged(const void* thread,uint32_t token,const uint32_t* args,uint32_t* argumentCount);
uint64_t d3d9TakeSkippedCalls();
/** A diagnostic switch from files/blur_flags. */
bool guestTestFlag(const char* name);
