#pragma once
#include <string>
#include <vector>
// Maps the owner's PE data, binds imports, tests lifted code and attempts CRT
// entry until the first unsupported host service. Returns an honest status.
std::string connectGuestRuntime(const char* executable);
void requestGuestRuntimeStop();
void setGuestPaused(bool paused);
void setGuestDisplaySize(unsigned width,unsigned height);
void setGuestKey(unsigned scan,bool down);
void clearGuestInput();
bool guestDrivingControls();
// A message for the player that does not stop the game (shown by GameActivity); empty when none.
std::string takeGuestNotice();
// Physical gamepad seen by the game as a DirectInput joystick: axes X, Y, Z
// (triggers), Rx, Ry, Rz in -1..1; buttons A B X Y LB RB Back Start LS RS as bits.
// XInput user 0-3 (split screen: one Android controller per player).
void setGuestPad(unsigned user,const float axes[6],float leftTrigger,float rightTrigger,uint32_t buttons,int hatX,int hatY);
// Bit n: XInput user n has a controller (user 0 always answers: touch overlay).
void setGuestPadUsers(uint32_t mask);
void setGuestPadConnected(bool connected);
// True while the game has the joystick acquired (then the pad stops emulating keys).
bool guestGamepadInUse();
// Launcher option; only before the guest boots.
void setGuestWidescreen(bool enabled);
void setGuestOnlineServer(const std::string& host);
void setGuestNetworkIdentity(uint64_t identity);
// Android net_handle_t of the Wi-Fi/Ethernet network (0: none) for LAN games.
void setGuestLanNetwork(uint64_t handle);
/** Touch as mouse: x/y as a fraction of the game view; phase 0 down, 1 move, 2 up (left button). */
void setGuestPointer(float x,float y,int phase);
/** Posts WM_CHAR messages (the game's text fields read those); 8 is backspace. */
void typeGuestText(const std::vector<uint32_t>& characters);
void setGuestLanguage(const char* language);
void setGuestResolution(unsigned width,unsigned height);
void setGuestFrameLimit(unsigned framesPerSecond);
/** false: NetServices.NetworkConnectionActive reports no network at the start-up check only, so the game skips its online-account screen; LAN and online screens still see the real state. */
void setGuestOnlineLogin(bool show);
/** The game's graphical detail (1-4) written to its settings.xml before it starts; 0 leaves the file alone. */
void setGuestGraphicalDetail(int detail);
