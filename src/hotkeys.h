#pragma once
#include <windows.h>
#include <array>
#include <string>

namespace hotkeys {
// This order is also used in the portable shortcut file. IDs describe actions,
// so the same key can be bound to different actions with different modifiers.
enum Action { play, previous, next, volumeUp, volumeDown, count };
struct Binding {
    UINT key;
    UINT modifiers=MOD_CONTROL|MOD_ALT;
    bool enabled=true;
    bool operator==(const Binding&) const = default;
};
using Bindings=std::array<Binding,count>;
inline constexpr Bindings defaults{{{'P'},{VK_LEFT},{VK_RIGHT},{VK_UP},{VK_DOWN}}};
inline constexpr const wchar_t* names[count]{L"播放 / 暂停",L"上一曲",L"下一曲",L"音量增加",L"音量减少"};
std::wstring label(Binding binding,bool compact=false);
UINT modifiers();
}
