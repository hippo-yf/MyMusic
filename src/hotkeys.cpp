#include "app.h"
#include <fstream>

namespace fs=std::filesystem;

namespace hotkeys {
namespace {
// While the field has keyboard focus, let WM_KEYDOWN reach it even for a
// chord another application registered. No background input or hooks.
bool captureShortcuts(bool capture) {
    const RAWINPUTDEVICE keyboard{0x01,0x06,DWORD(capture?RIDEV_NOHOTKEYS:RIDEV_REMOVE),nullptr};
    return RegisterRawInputDevices(&keyboard,1,sizeof(keyboard))!=FALSE;
}

bool modifierKey(UINT key) {
    return key==VK_CONTROL || key==VK_SHIFT || key==VK_MENU || key==VK_LWIN || key==VK_RWIN ||
           (key>=VK_LSHIFT && key<=VK_RMENU);
}

bool valid(Binding b) {
    if (b.modifiers & ~(MOD_CONTROL|MOD_ALT|MOD_SHIFT)) return false;
    if (b.key>=VK_F1 && b.key<=VK_F24) return b.key!=VK_F12;
    if (b.key>=VK_VOLUME_MUTE && b.key<=VK_MEDIA_PLAY_PAUSE) return true;
    // Ordinary typing and unmodified arrow keys must stay in the foreground app.
    if (!(b.modifiers & (MOD_CONTROL|MOD_ALT))) return false;
    return b.key==VK_SPACE || b.key==VK_RETURN || b.key==VK_BACK ||
           (b.key>=VK_PRIOR && b.key<=VK_DOWN) || b.key==VK_INSERT || b.key==VK_DELETE ||
           (b.key>='0' && b.key<='9') || (b.key>='A' && b.key<='Z') ||
           (b.key>=VK_NUMPAD0 && b.key<=VK_DIVIDE) ||
           (b.key>=VK_OEM_1 && b.key<=VK_OEM_3) || (b.key>=VK_OEM_4 && b.key<=VK_OEM_8) ||
           b.key==VK_OEM_102;
}

int duplicate(const Bindings& keys,int index) {
    if (keys[index].enabled) {
        for (int i=0;i<count;++i)
            if (i!=index && keys[i]==keys[index]) return i;
    }
    return -1;
}

std::wstring keyName(UINT key) {
    if ((key>='0' && key<='9') || (key>='A' && key<='Z')) return std::wstring(1,wchar_t(key));
    if (key>=VK_F1 && key<=VK_F24) return L"F"+std::to_wstring(key-VK_F1+1);
    if (key>=VK_NUMPAD0 && key<=VK_NUMPAD9) return L"Num "+std::to_wstring(key-VK_NUMPAD0);
    switch (key) {
    case VK_LEFT: return L"←";
    case VK_RIGHT: return L"→";
    case VK_UP: return L"↑";
    case VK_DOWN: return L"↓";
    case VK_PRIOR: return L"PgUp";
    case VK_NEXT: return L"PgDn";
    case VK_SPACE: return L"空格";
    case VK_BACK: return L"退格";
    case VK_RETURN: return L"回车";
    case VK_INSERT: return L"Ins";
    case VK_DELETE: return L"Del";
    case VK_VOLUME_UP: return L"音量+";
    case VK_VOLUME_DOWN: return L"音量−";
    case VK_VOLUME_MUTE: return L"静音";
    case VK_MEDIA_NEXT_TRACK: return L"下一曲";
    case VK_MEDIA_PREV_TRACK: return L"上一曲";
    case VK_MEDIA_PLAY_PAUSE: return L"播放/暂停";
    case VK_MEDIA_STOP: return L"停止";
    }
    wchar_t name[40]{};
    auto scan=MapVirtualKeyW(key,MAPVK_VK_TO_VSC_EX);
    if (scan && GetKeyNameTextW((scan&255)<<16 | (scan>255?1<<24:0),name,40)>0) return name;
    return L"VK "+std::to_wstring(key);
}

// Keep key changes independent of playlist size and playlist format versions.
// MHK, version, then one (VK, modifiers, enabled) triple per action.
using File=std::array<unsigned char,4+3*count>;

Bindings load(const fs::path& path) {
    std::ifstream in(path,std::ios::binary);
    File data{};
    if (!in.read(reinterpret_cast<char*>(data.data()),data.size()) || in.peek()!=EOF ||
        data[0]!='M' || data[1]!='H' || data[2]!='K' || data[3]!=1) return defaults;
    auto keys=defaults;
    for (int i=0;i<count;++i) {
        const int p=4+3*i;
        keys[i]={data[p],data[p+1],data[p+2]!=0};
        if (data[p+2]>1 || !valid(keys[i])) return defaults;
    }
    for (int i=0;i<count;++i) if (duplicate(keys,i)>=0) return defaults;
    return keys;
}

bool save(const fs::path& path,const Bindings& keys) {
    if (path.empty()) return false;
    File data{'M','H','K',1};
    for (int i=0;i<count;++i) {
        const int p=4+3*i;
        data[p]=static_cast<unsigned char>(keys[i].key);
        data[p+1]=static_cast<unsigned char>(keys[i].modifiers);
        data[p+2]=keys[i].enabled;
    }
    std::error_code ec;
    fs::create_directories(path.parent_path(),ec);
    if (ec) return false;
    auto temp=path;
    temp+=L"."+std::to_wstring(GetCurrentProcessId())+L".tmp";
    std::ofstream out(temp,std::ios::binary);
    if (!out) return false;
    out.write(reinterpret_cast<const char*>(data.data()),data.size());
    out.close();
    if (out && MoveFileExW(temp.c_str(),path.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH))
        return true;
    fs::remove(temp,ec);
    return false;
}
}

UINT modifiers() {
    return (GetKeyState(VK_CONTROL)<0?MOD_CONTROL:0) | (GetKeyState(VK_MENU)<0?MOD_ALT:0) |
           (GetKeyState(VK_SHIFT)<0?MOD_SHIFT:0) |
           (GetKeyState(VK_LWIN)<0 || GetKeyState(VK_RWIN)<0?MOD_WIN:0);
}

std::wstring label(Binding b,bool compact) {
    std::wstring text;
    auto append=[&](std::wstring_view part) {
        if (!text.empty()) text+=compact?L"+":L" + ";
        text+=part;
    };
    if (b.modifiers&MOD_CONTROL) append(L"Ctrl");
    if (b.modifiers&MOD_ALT) append(L"Alt");
    if (b.modifiers&MOD_SHIFT) append(L"Shift");
    if (b.modifiers&MOD_WIN) append(L"Win");
    append(b.key?keyName(b.key):L"…");
    return text;
}
}

void App::enablePlaybackHotkeys() {
    if (!statePath_.empty()) hotkeyFile_=statePath_.parent_path()/L"MyMusic.hotkeys";
    installHotkeys(hotkeyFile_.empty()?hotkeys::defaults:hotkeys::load(hotkeyFile_));
}

void App::installHotkeys(const hotkeys::Bindings& keys) {
    // Release changed entries together so a reset can also undo key swaps.
    for (int i=0;i<hotkeys::count;++i) {
        if (hotkeyRegistered_[i] && playbackHotkeys_[i]!=keys[i]) {
            UnregisterHotKey(window_,i+1);
            hotkeyRegistered_[i]=false;
        }
    }
    playbackHotkeys_=keys;
    retryPlaybackHotkeys();
}

void App::retryPlaybackHotkeys() {
    retryHotkeys_=false;
    for (int i=0;i<hotkeys::count;++i) {
        const auto& binding=playbackHotkeys_[i];
        if (!binding.enabled || hotkeyRegistered_[i]) continue;
        hotkeyRegistered_[i]=RegisterHotKey(window_,i+1,binding.modifiers|MOD_NOREPEAT,binding.key)!=FALSE;
        if (!hotkeyRegistered_[i]) retryHotkeys_=true;
    }
    if (panel_==Panel::hotkeys) refresh();
}

void App::releasePlaybackHotkeys() {
    if (recordingKey_>=0) cancelRecording();
    retryHotkeys_=false;
    for (int i=0;i<hotkeys::count;++i) {
        if (hotkeyRegistered_[i]) UnregisterHotKey(window_,i+1);
        hotkeyRegistered_[i]=false;
    }
}

void App::playbackHotkey(WPARAM id,LPARAM chord) {
    if (id<1 || id>hotkeys::count) return;
    const int index=static_cast<int>(id)-1;
    const auto& b=playbackHotkeys_[index];
    // Ignore a queued notification for a key that has just been reassigned.
    if (!hotkeyRegistered_[index] || HIWORD(chord)!=b.key || (UINT(LOWORD(chord))&~MOD_NOREPEAT)!=b.modifiers) return;
    if (recordingKey_>=0) {
        recordHotkey(b.key,b.modifiers);
        return;
    }
    switch (index) {
    case hotkeys::play: toggle(false); break; // Never open a picker in the background.
    case hotkeys::previous: step(-1); break;
    case hotkeys::next: step(1); break;
    case hotkeys::volumeUp: adjustVolume(.05); break;
    case hotkeys::volumeDown: adjustVolume(-.05); break;
    }
}

void App::cancelRecording() {
    if (recordingKey_>=0) hotkeys::captureShortcuts(false);
    recordingKey_=hotkeyIssue_=-1;
    hotkeyError_.clear();
    refreshSurface(floating_.window!=nullptr);
}

void App::changeHotkeys(hotkeys::Bindings keys,int index) {
    auto fail=[&](std::wstring message) {
        hotkeyIssue_=index;
        hotkeyError_=std::move(message);
        refresh();
    };
    if (index>=0) {
        const int other=hotkeys::duplicate(keys,index);
        if (other>=0) {
            fail(hotkeys::label(keys[index],true)+L" 已用于「"+hotkeys::names[other]+L"」");
            return;
        }
    }
    const auto old=playbackHotkeys_;
    installHotkeys(keys);
    if (index>=0 && keys[index].enabled && !hotkeyRegistered_[index]) {
        installHotkeys(old);
        fail(hotkeys::label(keys[index],true)+L" 已被其他程序占用或由系统保留");
        return;
    }
    if (keys!=old && !hotkeys::save(hotkeyFile_,keys)) {
        installHotkeys(old);
        fail(L"未能保存，已保留原设置。请检查目录写入权限");
        return;
    }
    cancelRecording();
    refresh();
}

void App::hotkeyClick(Hit target) {
    const int i=target.index;
    const bool same=recordingKey_==i;
    cancelRecording();
    if (target.control==Control::hotkeyDefaults) {
        changeHotkeys(hotkeys::defaults,-1);
        return;
    }
    if (i<0 || i>=hotkeys::count) return;
    if (target.control==Control::hotkeyField) {
        if (same) return;
        if (hotkeys::captureShortcuts(true)) recordingKey_=i;
        else {
            hotkeyIssue_=i;
            hotkeyError_=L"无法开始录入，请重新点击组合键";
        }
        return;
    }
    auto keys=playbackHotkeys_;
    if (target.control==Control::hotkeySwitch) keys[i].enabled=!keys[i].enabled;
    else keys[i]=hotkeys::defaults[i];
    changeHotkeys(keys,i);
}

void App::recordHotkey(UINT key,UINT mods) {
    if (recordingKey_<0) return;
    if (key==VK_ESCAPE) {cancelRecording();return;}
    if (hotkeys::modifierKey(key)) {refreshSurface(floating_.window!=nullptr);return;}
    auto keys=playbackHotkeys_;
    auto& binding=keys[recordingKey_];
    binding={key,mods};
    if (!hotkeys::valid(binding)) {
        hotkeyIssue_=recordingKey_;
        hotkeyError_=key==VK_F12 || (mods&MOD_WIN)?L"F12 和 Win 组合键由系统保留":
            L"请使用 Ctrl 或 Alt 组合键，也可单独使用功能键";
        refreshSurface(floating_.window!=nullptr);
        return;
    }
    changeHotkeys(keys,recordingKey_);
}

std::wstring App::shortcutTip(hotkeys::Action action) const {
    auto text=hotkeys::label(playbackHotkeys_[action],true);
    if (!playbackHotkeys_[action].enabled) text+=L"（已停用）";
    else if (!hotkeyRegistered_[action]) text+=L"（不可用）";
    return text;
}
