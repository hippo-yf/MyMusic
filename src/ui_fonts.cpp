#include "app.h"
#include <algorithm>
#include <cmath>
#include <commctrl.h>
#include <richedit.h>
#include <tom.h>
#include <winrt/base.h>

namespace {
using Microsoft::WRL::ComPtr;
using winrt::check_hresult;

std::wstring localizedName(IDWriteLocalizedStrings* names,const wchar_t* locale) {
    UINT32 index=0,length=0;
    BOOL exists=FALSE;
    if (FAILED(names->FindLocaleName(locale,&index,&exists)) || !exists) index=0;
    if (FAILED(names->GetStringLength(index,&length)) || !length || length>UiFonts::maxName) return {};
    std::wstring name(length+1,L'\0');
    if (FAILED(names->GetString(index,name.data(),length+1))) return {};
    name.resize(length);
    return name;
}

ComPtr<IDWriteFont> regularFont(IDWriteFontCollection* collection,UINT32 index) {
    ComPtr<IDWriteFontFamily> family;
    ComPtr<IDWriteFont> font;
    if (FAILED(collection->GetFontFamily(index,&family)) ||
        FAILED(family->GetFirstMatchingFont(DWRITE_FONT_WEIGHT_NORMAL,DWRITE_FONT_STRETCH_NORMAL,
                                           DWRITE_FONT_STYLE_NORMAL,&font)) || font->IsSymbolFont()) return {};
    return font;
}

bool supports(IDWriteFont* font,int script) {
    if (!font) return false;
    const std::wstring_view sample=script==UiFonts::chinese?L"中文音乐":L"AZaz09";
    for (const auto c:sample) {
        BOOL has=FALSE;
        if (FAILED(font->HasCharacter(c,&has)) || !has) return false;
    }
    return true;
}

LRESULT CALLBACK plainInput(HWND input,UINT msg,WPARAM wp,LPARAM lp,UINT_PTR,DWORD_PTR) {
    // The player owns all formatting. Pasted names and paths stay plain text.
    if (msg==WM_PASTE) return SendMessageW(input,EM_PASTESPECIAL,CF_UNICODETEXT,0);
    if (msg==WM_KEYDOWN && GetKeyState(VK_CONTROL)<0 && (wp=='B' || wp=='I' || wp=='U')) return 0;
    return DefSubclassProc(input,msg,wp,lp);
}
}

HWND App::textInput(HWND parent,const wchar_t* value,DWORD style) {
    auto create=[&](const wchar_t* type) {
        return CreateWindowExW(0,type,value,style|WS_CHILD|ES_AUTOHSCROLL,0,0,1,1,
                               parent,nullptr,GetModuleHandleW(nullptr),nullptr);
    };
    // Keep the system's native password masking and clipboard restrictions.
    if (!(style&(ES_CENTER|ES_PASSWORD))) {
        static const auto rich=LoadLibraryExW(L"msftedit.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (auto input=rich?create(MSFTEDIT_CLASS):nullptr) {
            SetWindowSubclass(input,plainInput,1,0);
            SendMessageW(input,EM_SETEVENTMASK,0,ENM_CHANGE);
            const auto options=SendMessageW(input,EM_GETLANGOPTIONS,0,0);
            SendMessageW(input,EM_SETLANGOPTIONS,0,options&~(IMF_AUTOFONT|IMF_AUTOFONTSIZEADJUST));
            return input;
        }
    }
    return create(L"EDIT");
}

void App::styleInput(HWND input,bool theme) {
    ComPtr<IUnknown> ole;
    ComPtr<ITextDocument> document;
    if (!SendMessageW(input,EM_GETOLEINTERFACE,0,reinterpret_cast<LPARAM>(ole.GetAddressOf())) ||
        !ole || FAILED(ole.As(&document))) {
        if (theme) InvalidateRect(input,nullptr,TRUE);
        return;
    }
    std::wstring value(GetWindowTextLengthW(input)+1,L'\0');
    value.resize(GetWindowTextW(input,value.data(),int(value.size())));
    auto rgb=[](Color c) {return RGB((c>>16)&255,(c>>8)&255,c&255);};
    const auto mask=SendMessageW(input,EM_SETEVENTMASK,0,0);
    // TOM ranges leave the native selection, insertion point and undo history intact.
    long count=0;
    document->Freeze(&count);
    document->Undo(tomSuspend,nullptr);
    if (theme) {
        SendMessageW(input,EM_SETBKGNDCOLOR,0,rgb(palette().hover));
        CHARFORMAT2W color{};
        color.cbSize=sizeof(color);
        color.dwMask=CFM_COLOR;
        color.crTextColor=rgb(palette().ink);
        SendMessageW(input,EM_SETCHARFORMAT,SCF_DEFAULT,reinterpret_cast<LPARAM>(&color));
    }
    const auto& faces=g_.uiFonts();
    UiFonts::runs(value,[&](size_t begin,size_t end,int script) {
        ComPtr<ITextRange> range;
        ComPtr<ITextFont> font;
        if (FAILED(document->Range(LONG(begin),LONG(end),&range)) || FAILED(range->GetFont(&font))) return;
        if (auto name=SysAllocString(faces.family(script))) {
            font->SetName(name);
            SysFreeString(name);
        }
        if (theme) font->SetForeColor(rgb(palette().ink));
    });
    document->Undo(tomResume,nullptr);
    document->Unfreeze(&count);
    SendMessageW(input,EM_SETEVENTMASK,0,mask);
    if (theme) InvalidateRect(input,nullptr,TRUE);
}

void Graphics::setFonts(UiFonts fonts,bool refreshInstalled) {
    // Portable settings may name a font that is absent on this PC. Resolve
    // each side independently, without enumerating the whole collection.
    if (fonts.custom() || refreshInstalled) {
        Ptr<IDWriteFontCollection> collection;
        fonts_->GetSystemFontCollection(&collection,refreshInstalled);
        for (int script:{UiFonts::chinese,UiFonts::english}) {
            auto& name=fonts.names[script];
            if (name.empty()) continue;
            UINT32 index{};
            BOOL found=FALSE;
            if (!collection || name.find(L'\0')!=name.npos ||
                FAILED(collection->FindFamilyName(name.c_str(),&index,&found)) || !found ||
                !supports(regularFont(collection.Get(),index).Get(),script)) name.clear();
        }
    }
    if (fonts==uiFonts_ && !refreshInstalled) return;
    uiFonts_=std::move(fonts);
    textRuns_={};
    nextRun_=0;
    formats_.clear();
    artistLabel_={};
    albumLabel_={};
    trackCount_={};
    lyricRuns_={};
}

FontLists Graphics::fontChoices() {
    FontLists lists;
    lists[UiFonts::chinese].push_back({{},L"微软雅黑 UI"});
    lists[UiFonts::english].push_back({{},L"Segoe UI"});
    Ptr<IDWriteFontCollection> collection;
    if (FAILED(fonts_->GetSystemFontCollection(&collection,TRUE))) return lists;
    const auto count=collection->GetFontFamilyCount();
    for (UINT32 i=0;i<count;++i) {
        const auto font=regularFont(collection.Get(),i);
        Ptr<IDWriteFontFamily> family;
        Ptr<IDWriteLocalizedStrings> names;
        if (!font || FAILED(font->GetFontFamily(&family)) || FAILED(family->GetFamilyNames(&names))) continue;
        const auto key=localizedName(names.Get(),L"en-us");
        if (key.empty() || key.front()==L'@') continue;
        for (int script:{UiFonts::chinese,UiFonts::english}) {
            if (key==UiFonts::defaults[script] || !supports(font.Get(),script)) continue;
            auto label=script==UiFonts::chinese?localizedName(names.Get(),L"zh-cn"):key;
            lists[script].push_back({key,label.empty()?key:label});
        }
    }
    for (auto& list:lists)
        std::sort(list.begin()+1,list.end(),[](const auto& a,const auto& b) {
            return _wcsicmp(a.label.c_str(),b.label.c_str())<0;
        });
    return lists;
}

void Graphics::fontPreview(FontChoice& choice,int script,Rect rect,Color color) {
    if (!choice.preview) {
        const auto sample=script==UiFonts::chinese?L"字":L"Aa";
        const UINT32 size=script==UiFonts::chinese?1:2;
        check_hresult(fonts_->CreateTextLayout(sample,size,textFormat(sample,16,400,Align::center),
                                               rect.width(),rect.height(),&choice.preview));
        const auto face=choice.family.empty()?UiFonts::defaults[script]:choice.family.c_str();
        check_hresult(choice.preview->SetFontFamilyName(face,{0,size}));
    }
    target_->DrawTextLayout({rect.left,rect.top},choice.preview.Get(),brush(color),D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

float App::FontPanel::limit(Rect r,int script) const {
    return std::max(0.f,rowHeight*matches[script].size()-r.height());
}

Rect App::FontPanel::thumb(Rect r,int script) const {
    const auto range=limit(r,script);
    if (!range) return {};
    const float height=std::max(24.f,r.height()*r.height()/(range+r.height()));
    const float top=r.top+(r.height()-height)*scroll[script]/range;
    return {r.right-4,top,r.right,top+height};
}

void App::openFonts() {
    auto& panel=fontPanel_;
    panel.active=UiFonts::chinese;
    if (panel.lists[0].empty()) panel.lists=g_.fontChoices();
    filterFonts({});
}

void App::filterFonts(std::wstring query) {
    auto& panel=fontPanel_;
    panel.query=std::move(query);
    auto matches=[&](std::wstring_view name) {
        return !name.empty() && FindStringOrdinal(FIND_FROMSTART,name.data(),int(name.size()),
                                                   panel.query.data(),int(panel.query.size()),TRUE)>=0;
    };
    for (int script:{UiFonts::chinese,UiFonts::english}) {
        const auto& list=panel.lists[script];
        auto& indices=panel.matches[script];
        indices.clear();
        int selected=0;
        for (int i=0;i<int(list.size());++i) {
            const auto& face=list[i];
            if (!panel.query.empty() && !matches(face.label) &&
                !matches(i?face.family.c_str():UiFonts::defaults[script])) continue;
            if (face.family==g_.uiFonts().names[script]) selected=int(indices.size());
            indices.push_back(i);
        }
        const auto r=ui_.fontLists[script];
        const float y=(selected+.5f)*FontPanel::rowHeight;
        panel.scroll[script]=std::clamp(y-r.height()*.5f,0.f,panel.limit(r,script));
    }
    if (panel.matches[panel.active].empty()) panel.active=1-panel.active;
    refreshSurface(floating_.window!=nullptr);
}

void App::applyFonts(const UiFonts& fonts,bool refreshInstalled) {
    lib_.session.uiFonts=fonts;
    g_.setFonts(fonts,refreshInstalled);
    resetLyricPage();
    lyricOverflow_=false;
    searchFontHeight_=0;
    if (edit_) styleInput(edit_,true);
    layout();
    refresh();
}

void App::chooseFont(int script,int index) {
    const auto& matches=fontPanel_.matches[script];
    if (index<0 || index>=int(matches.size())) return;
    fontPanel_.active=script;
    auto fonts=lib_.session.uiFonts;
    fonts.names[script]=fontPanel_.lists[script][matches[index]].family;
    if (fonts!=lib_.session.uiFonts) applyFonts(fonts);
}

void App::scrollFonts(int script,float position) {
    auto& panel=fontPanel_;
    panel.active=script;
    panel.scroll[script]=std::clamp(position,0.f,panel.limit(ui_.fontLists[script],script));
    hover_=cursorHit();
    refreshSurface(floating_.window!=nullptr);
}

void App::fontKey(UINT key) {
    auto& panel=fontPanel_;
    if (key==VK_ESCAPE && !panel.query.empty()) {click({Control::fontClear});return;}
    if (key==VK_ESCAPE || key==VK_RETURN) {openPanel(Panel::none);return;}
    if (key==VK_TAB || key==VK_LEFT || key==VK_RIGHT) {
        panel.active=key==VK_TAB?1-panel.active:int(key==VK_RIGHT);
        refreshSurface(floating_.window!=nullptr);
        return;
    }
    const int script=panel.active;
    const auto& matches=panel.matches[script];
    if (matches.empty()) return;
    int index=0;
    while (index<int(matches.size()) &&
           panel.lists[script][matches[index]].family!=g_.uiFonts().names[script]) ++index;
    if (index==int(matches.size())) index=-1;
    const auto r=ui_.fontLists[script];
    const int page=std::max(1,int(r.height()/FontPanel::rowHeight));
    if (key==VK_UP) --index;
    else if (key==VK_DOWN) ++index;
    else if (key==VK_PRIOR) index-=page;
    else if (key==VK_NEXT) index+=page;
    else if (key==VK_HOME) index=0;
    else if (key==VK_END) index=int(matches.size())-1;
    else return;
    index=std::clamp(index,0,int(matches.size())-1);
    chooseFont(script,index);
    const float y=index*FontPanel::rowHeight;
    scrollFonts(script,std::max(y+FontPanel::rowHeight-r.height(),std::min(panel.scroll[script],y)));
}

Hit App::fontHit(Point p) const {
    if (ui_.fontDefaults.contains(p)) return {Control::fontDefaults};
    if (ui_.fontSearch.contains(p)) {
        const bool clear=!fontPanel_.query.empty() && p.x>ui_.fontSearch.right-24;
        return {clear?Control::fontClear:Control::fontSearch};
    }
    for (int script:{UiFonts::chinese,UiFonts::english}) {
        const auto r=ui_.fontLists[script];
        if (!r.contains(p)) continue;
        if (p.x>=r.right-10 && fontPanel_.limit(r,script)>0) return {Control::fontScroll,script};
        const int index=int((p.y-r.top+fontPanel_.scroll[script])/FontPanel::rowHeight);
        if (index<int(fontPanel_.matches[script].size()))
            return {script==UiFonts::chinese?Control::fontChinese:Control::fontEnglish,index};
    }
    return {Control::panelBody};
}

void App::drawFonts() {
    const auto& t=palette();
    const auto r=ui_.panel;
    const auto reset=ui_.fontDefaults;
    if (hover_.control==Control::fontDefaults) g_.fill(reset,t.hover,7);
    const auto color=hover_.control==Control::fontDefaults?t.accent:t.secondary;
    if (reset.width()<40) g_.icon(Icon::refresh,reset.cx(),reset.cy(),16,color);
    else g_.text(L"恢复默认",reset,13,color,500,Align::center);
    auto& panel=fontPanel_;
    const auto search=ui_.fontSearch;
    if (search.width()>0) {
        g_.fill(search,t.hover,8);
        g_.outline(search,edit_ && GetFocus()==edit_?t.accent:t.rail,8);
        g_.icon(Icon::search,search.left+14,search.cy(),14,t.secondary);
        if (!edit_) g_.text(L"搜索字体",{search.left+27,search.top,search.right-6,search.bottom},13,t.secondary);
        if (!panel.query.empty()) g_.icon(Icon::close,search.right-13,search.cy(),13,
                                         hover_.control==Control::fontClear?t.accent:t.secondary);
    }
    for (int script:{UiFonts::chinese,UiFonts::english}) {
        const auto area=ui_.fontLists[script];
        const bool chinese=script==UiFonts::chinese,slim=area.width()<170;
        const auto control=chinese?Control::fontChinese:Control::fontEnglish;
        auto& list=panel.lists[script];
        const auto& matches=panel.matches[script];
        auto selected=std::find_if(list.begin(),list.end(),[&](const FontChoice& f) {
            return f.family==g_.uiFonts().names[script];
        });
        const float y=area.top-22;
        const bool active=panel.active==script,compact=area.width()<110;
        const std::wstring_view title=chinese?L"中文字体":L"英文字体";
        const float titleSize=compact?12.f:14.f;
        const float left=area.left+(compact?1:4);
        const float countLeft=left+titleSize*title.size()+4;
        auto count=std::to_wstring(matches.size());
        if (!panel.query.empty() && !slim) count+=L"/"+std::to_wstring(list.size());
        const float width=std::min(std::max(26.f,12.f+7.f*count.size()),area.right-countLeft-2);
        const auto countBox=box(countLeft+width*.5f,y,width,compact?18.f:21.f);
        g_.text(title,{left,y-13,countLeft-2,y+13},titleSize,active?t.accent:t.ink,600);
        if (!slim && selected!=list.end())
            g_.text(selected->label,{countBox.right+8,y-12,area.right-6,y+12},12,t.secondary,400,Align::right);
        g_.fill(countBox,active?t.light:t.hover,8);
        g_.text(count,countBox,compact?10.f:11.5f,active?t.accent:t.ink,600,Align::center);
        g_.fill({area.left,area.top-5,area.right,area.top-4},t.rail);
        g_.clip(area);
        const float scroll=panel.scroll[script];
        const float height=FontPanel::rowHeight;
        if (matches.empty()) g_.text(L"无匹配字体",area,13,t.secondary,400,Align::center);
        for (int i=int(scroll/height);i<int(matches.size());++i) {
            const float top=area.top+i*height-scroll;
            if (top>=area.bottom) break;
            const Rect row{area.left,top+1,area.right-10,top+height-1};
            auto& face=list[matches[i]];
            const bool on=list.begin()+matches[i]==selected;
            if (on || hover_==Hit{control,i}) g_.fill(row,on?t.light:t.hover,7);
            if (on) g_.fill(box(row.left+3,row.cy(),3,14),t.accent,1.5f);
            const auto ink=on?t.accent:t.ink;
            if (!slim) g_.fontPreview(face,script,box(row.left+25,row.cy(),32,28),ink);
            const float badge=!slim && face.family.empty()?38.f:0.f;
            g_.text(face.label,{row.left+(slim?9:47),row.top,row.right-6-badge,row.bottom},
                    slim?12.f:13.f,ink,on?600:400);
            if (badge) g_.text(L"默认",box(row.right-22,row.cy(),32,21),11,t.secondary,400,Align::center);
        }
        const auto bar=panel.thumb(area,script);
        if (bar.height()>0) g_.fill(bar,hover_==Hit{Control::fontScroll,script}?t.accent:t.rail,2);
        g_.unclip();
    }
    g_.fill({r.left+20,r.bottom-46,r.right-20,r.bottom-45},t.rail);
    g_.text(r.width()<360?L"月光  Music  01:23":L"月光下的旋律    Moonlight    01:23",
            box(r.cx(),r.bottom-24,r.width()-24,34),r.width()<360?15.f:18.f,t.ink,500,Align::center);
}
