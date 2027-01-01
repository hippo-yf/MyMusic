#pragma once
#include <windows.h>
#include <stdexcept>

// Both sent messages and direct key handlers read the thread's modifiers.
// This changes only that thread, without synthesizing desktop input.
class TestKeyboard {
    BYTE saved[256]{};
public:
    explicit TestKeyboard(UINT modifiers=0) {
        BYTE state[256]{};
        if (modifiers&MOD_CONTROL) state[VK_CONTROL]=0x80;
        if (modifiers&MOD_SHIFT) state[VK_SHIFT]=0x80;
        if (modifiers&MOD_ALT) state[VK_MENU]=0x80;
        if (!GetKeyboardState(saved) || !SetKeyboardState(state))
            throw std::runtime_error("set test thread keyboard state");
    }
    ~TestKeyboard() { SetKeyboardState(saved); }
    TestKeyboard(const TestKeyboard&)=delete;
    TestKeyboard& operator=(const TestKeyboard&)=delete;
};

inline void sendTestKey(HWND hwnd,UINT key,UINT modifiers=0) {
    TestKeyboard keyboard(modifiers);
    SendMessageW(hwnd,WM_KEYDOWN,key,0);
}
