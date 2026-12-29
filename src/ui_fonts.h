#pragma once
#include <array>
#include <string>
#include <string_view>

struct UiFonts {
    static constexpr int chinese=0,english=1;
    static constexpr const wchar_t* defaults[]{L"Microsoft YaHei UI",L"Segoe UI"};
    static constexpr unsigned maxName=128;
    // An empty family uses the built-in default for that script.
    std::array<std::wstring,2> names;
    bool custom() const { return !names[chinese].empty() || !names[english].empty(); }
    const wchar_t* family(int script) const {
        return names[script].empty()?defaults[script]:names[script].c_str();
    }
    bool operator==(const UiFonts&) const = default;

    static int script(wchar_t c) {
        return (c>=0x2e80 && c<=0xd7ff) || (c>=0xf900 && c<=0xfaff) ||
               (c>=0xfe10 && c<=0xfe6f) || (c>=0xff01 && c<=0xffef) ||
               (c>=0xd840 && c<=0xd8bf) || (c>=0x2018 && c<=0x201f) ||
               c==0x2014 || c==0x2026 ? chinese : english;
    }
    // Positions stay in UTF-16 units for DirectWrite, lyric timing and the editor.
    template<class F> static void runs(std::wstring_view text,F visit) {
        if (text.empty()) return;
        size_t begin=0;
        int current=script(text.front());
        for (size_t i=1;i<text.size();++i) {
            const auto c=text[i];
            if ((c>=0xdc00 && c<=0xdfff) || (c>=0x300 && c<=0x36f) ||
                (c>=0xfe00 && c<=0xfe0f) || c==0x200d) continue;
            const int next=script(c);
            if (next==current) continue;
            visit(begin,i,current);
            current=next;
            begin=i;
        }
        visit(begin,text.size(),current);
    }
};
