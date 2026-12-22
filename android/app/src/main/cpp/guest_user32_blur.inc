// user32 entries Blur.exe and binkw32.dll use that the Most Wanted HLE did not
// need: the display and its modes, the window station, keyboard layout, raw
// input registration and device contexts. Included inside the runtime
// namespace after guest_kernel.inc. One display: the Android surface.

// BOOL EnumDisplayDevicesA(device, index, DISPLAY_DEVICEA* info, flags)
void enumDisplayDevicesA(){
    uint32_t device=arg(0),index=arg(1),info=arg(2);
    if(device||index>0){lastError=18;ret(0,4);return;}   // one adapter, no monitors list
    uint32_t cb=read32(info);if(cb<424){lastError=87;ret(0,4);return;}
    std::memset(ptr(info+4,420),0,420);
    auto put=[&](uint32_t offset,const char* text,uint32_t cap){std::size_t n=std::min<std::size_t>(std::strlen(text),cap-1);std::memcpy(ptr(info+offset,n),text,n);};
    put(4,"\\\\.\\DISPLAY1",32);                 // DeviceName
    put(36,"Android Vulkan Display",128);        // DeviceString
    write32(info+164,0x00000001|0x00000004);     // StateFlags: ATTACHED_TO_DESKTOP | PRIMARY_DEVICE
    put(168,"PCI\\VEN_5143&DEV_0610",128);       // DeviceID (Adreno vendor id 0x5143)
    put(296,"\\Registry\\Machine\\System\\Video\\Android",128);   // DeviceKey
    ret(1,4);
}
// Display modes offered: the device surface first, then common 16:9 / 16:10
// sizes that fit inside it, all 32-bit at 60 Hz.
static std::vector<std::pair<uint32_t,uint32_t>> displayModes(){
    uint32_t w=displayWidth.load(),h=displayHeight.load();
    std::vector<std::pair<uint32_t,uint32_t>> modes;
    for(auto m:std::initializer_list<std::pair<uint32_t,uint32_t>>{{640,480},{800,600},{1024,768},{1280,720},{1280,800},{1366,768},{1600,900},{1920,1080}})
        if(m.first<=w&&m.second<=h)modes.push_back(m);
    if(std::find(modes.begin(),modes.end(),std::make_pair(w,h))==modes.end())modes.push_back({w,h});
    return modes;
}
static void fillDevMode(uint32_t dm,uint32_t width,uint32_t height){
    std::memset(ptr(dm,156),0,156);
    const char* name="\\\\.\\DISPLAY1";std::memcpy(ptr(dm,std::strlen(name)),name,std::strlen(name));
    uint16_t spec=0x0401,size=156;std::memcpy(ptr(dm+32,2),&spec,2);std::memcpy(ptr(dm+36,2),&size,2);
    write32(dm+40,0x00040000|0x00080000|0x00100000|0x00400000);   // BITSPERPEL|PELSWIDTH|PELSHEIGHT|DISPLAYFREQUENCY
    write32(dm+104,32);write32(dm+108,width);write32(dm+112,height);write32(dm+120,60);
}
// BOOL EnumDisplaySettingsA(device, modeNum, DEVMODEA*)
void enumDisplaySettingsA(){
    uint32_t mode=arg(1),dm=arg(2);
    if(mode==0xffffffffu||mode==0xfffffffeu){fillDevMode(dm,displayWidth.load(),displayHeight.load());ret(1,3);return;}  // CURRENT / REGISTRY
    auto modes=displayModes();
    if(mode>=modes.size()){ret(0,3);return;}
    fillDevMode(dm,modes[mode].first,modes[mode].second);ret(1,3);
}
// LONG ChangeDisplaySettingsA(devmode, flags): the surface size is the device's.
void changeDisplaySettingsA(){ret(0,2);}   // DISP_CHANGE_SUCCESSFUL
// BOOL SystemParametersInfoA(action, uiParam, pvParam, winIni)
void systemParametersInfoA(){
    uint32_t action=arg(0),out=arg(2);
    switch(action){
    case 0x0030:{int32_t r[4]={0,0,int32_t(displayWidth.load()),int32_t(displayHeight.load())};std::memcpy(ptr(out,16),r,16);break;}   // SPI_GETWORKAREA
    case 0x003A:case 0x0034:if(out){uint32_t cb=read32(out);if(cb>=8&&cb<=64)std::memset(ptr(out+4,cb-4),0,cb-4);}break;   // SPI_GETSTICKYKEYS / FILTERKEYS
    case 0x0035:if(out){uint32_t cb=read32(out);if(cb>=8&&cb<=64)std::memset(ptr(out+4,cb-4),0,cb-4);}break;              // SPI_GETTOGGLEKEYS
    case 0x0010:if(out)write32(out,0);break;   // SPI_GETSCREENSAVEACTIVE
    default:if(out&&action<0x1000&&(action&1)==0)write32(out,0);break;   // other GET*: off/zero
    }
    ret(1,4);
}
void getKeyboardLayoutNameA(){const char* n="00000409";std::memcpy(ptr(arg(0),9),n,9);ret(1,1);}
void processWindowStation(){ret(0x5f000004,0);}
// BOOL GetUserObjectInformationW(h, index, info, length, needed): UOI_FLAGS of
// the interactive, visible window station.
void userObjectInformationW(){
    uint32_t index=arg(1),info=arg(2),length=arg(3),needed=arg(4);
    if(index!=1){lastError=87;ret(0,5);return;}
    if(needed)write32(needed,12);
    if(length<12){lastError=122;ret(0,5);return;}
    write32(info,0);write32(info+4,0);write32(info+8,1);   // fInherit, fReserved, WSF_VISIBLE
    ret(1,5);
}
void findWindowNone(){ret(0,2);}                  // FindWindowA: no other instance's window
// BOOL RegisterRawInputDevices(RAWINPUTDEVICE* devices, count, size): the
// keyboard (usage page 1, usage 6) and the mouse (usage 2, from touches) are delivered as
// WM_INPUT to the target window (or the focus window when none is given).
void registerRawInputDevices(){
    uint32_t devices=arg(0),count=arg(1),size=arg(2);
    if(size!=12||!count||!devices){lastError=87;ret(0,3);return;}
    std::lock_guard<std::mutex> lock(messageMutex);
    for(uint32_t i=0;i<count;++i){uint32_t d=devices+i*12;
        uint16_t page=uint16_t(read32(d)),usage=uint16_t(read32(d)>>16);uint32_t flags=read32(d+4),target=read32(d+8);
        NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","RegisterRawInputDevices page=%u usage=%u flags=%x target=%08x",page,usage,flags,target);
        if(page==1&&usage==6)rawKeyboardTarget=(flags&1)?0:(target?target:UINT32_MAX);  // RIDEV_REMOVE
        if(page==1&&usage==2)rawMouseTarget=(flags&1)?0:(target?target:UINT32_MAX);
    }
    ret(1,3);
}
// UINT GetRawInputData(HRAWINPUT, command, data, size*, headerSize): RID_INPUT
// (0x10000003) or RID_HEADER (0x10000005) of a keyboard or mouse event posted above.
void rawInputData(){
    uint32_t handle=arg(0),command=arg(1),data=arg(2),size=arg(3),header=arg(4);
    if(header!=16||!size||(command!=0x10000003&&command!=0x10000005)||handle<rawInputHandleBase||handle>=rawInputHandleBase+rawInputSlots*4||(handle&3)){
        lastError=87;ret(0xffffffffu,5);return;}
    RawKeyboardInput input;{std::lock_guard<std::mutex> lock(messageMutex);input=rawInputs[(handle-rawInputHandleBase)/4];}
    const bool mouse=input.mouseButtons!=0;const uint32_t total=mouse?40:32;
    uint32_t need=command==0x10000003?total:16;
    if(!data){write32(size,need);ret(0,5);return;}
    if(read32(size)<need){lastError=122;ret(0xffffffffu,5);return;}
    write32(data,mouse?0:1);write32(data+4,total);write32(data+8,0x0ad0beefu);write32(data+12,0);   // RIM_TYPEMOUSE/KEYBOARD, size, hDevice, wParam
    if(mouse){
        // RAWMOUSE: buttons only; the position comes from WM_MOUSEMOVE.
        if(need==total){std::memset(ptr(data+16,24),0,24);write32(data+20,input.mouseButtons);}
        static unsigned clicks=0;if(++clicks<=12)NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","GetRawInputData mouse buttons=%x from=%08x",input.mouseButtons,g_cur_func);
        ret(need,5);return;
    }
    if(need==total){
        auto* k=static_cast<uint8_t*>(ptr(data+16,16));std::memset(k,0,16);
        std::memcpy(k,&input.makeCode,2);std::memcpy(k+2,&input.flags,2);std::memcpy(k+6,&input.vkey,2);std::memcpy(k+8,&input.message,4);
    }
    static unsigned logged=0;if(++logged<=12)NFS_RUNTIME_LOG(ANDROID_LOG_INFO,"BLUR","GetRawInputData make=%02x flags=%u vk=%02x from=%08x",input.makeCode,input.flags,input.vkey,g_cur_func);
    ret(need,5);
}
void clipCursor(){ret(1,1);}
void clientToScreen(){ret(1,2);}                   // the client area is the whole screen at 0,0
void screenToClient(){ret(1,2);}
void enableWindow(){ret(0,2);}
void dlgItemNone(){ret(0,2);}
// HDC GetDC(hwnd) / ReleaseDC: a token; GDI drawing on it is not supported.
void getDcToken(){ret(0x0dc00004,1);}
void releaseDc(){ret(1,2);}
void isWindowVisible(){ret(1,1);}
void windowThreadProcessId(){if(arg(1))write32(arg(1),uint32_t(getpid()));ret(1,2);}
void topWindowNone(){ret(0,1);}
void windowNone(){ret(0,2);}
void classLongZero(){ret(0,2);}

const std::map<std::string,recomp_func_t> blurUser32Functions={
    {"EnumDisplayDevicesA",enumDisplayDevicesA},{"EnumDisplaySettingsA",enumDisplaySettingsA},
    {"ChangeDisplaySettingsA",changeDisplaySettingsA},{"SystemParametersInfoA",systemParametersInfoA},
    {"GetKeyboardLayoutNameA",getKeyboardLayoutNameA},{"GetProcessWindowStation",processWindowStation},
    {"GetUserObjectInformationW",userObjectInformationW},{"FindWindowA",findWindowNone},
    {"RegisterRawInputDevices",registerRawInputDevices},{"GetRawInputData",rawInputData},
    {"ClipCursor",clipCursor},{"ClientToScreen",clientToScreen},{"ScreenToClient",screenToClient},
    {"EnableWindow",enableWindow},{"GetDlgItem",dlgItemNone},{"GetDC",getDcToken},{"ReleaseDC",releaseDc},
    {"IsWindowVisible",isWindowVisible},{"GetWindowThreadProcessId",windowThreadProcessId},
    {"GetTopWindow",topWindowNone},{"GetWindow",windowNone},{"GetClassLongA",classLongZero},
};
