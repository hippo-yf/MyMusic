#include "app.h"
#include <algorithm>
#include <format>

void App::changeEqCount(int count) {
    if (count<Bands::minimum || count>Bands::maximum || count==lib_.gains.size()) return;
    // Always derive previews from the last edited curve. Scrolling down to
    // three and back must not progressively smooth or round away the edits.
    const auto source=lib_.eqSource().value_or(lib_.gains);
    if (setBands(source.resample(count)) && source.size()!=count) lib_.eqSource()=source;
}

int App::lastEqPage() const {
    return std::max(0,static_cast<int>(lib_.userPresets.size())-1)/ui_.eqPageSize;
}

void App::changeEqPage(int delta) {
    eqPage_=std::clamp(eqPage_+delta,0,lastEqPage());
    hover_=cursorHit();
    showTip_=false;
    refresh();
}

Hit App::eqHit(Point p) const {
    using enum Control;
    for (int i=0;i<static_cast<int>(ui_.eqCounts.size());++i)
        if (ui_.eqCounts[i].contains(p)) return {eqCount,Bands::minimum+i};
    for (int i=0;i<static_cast<int>(ui_.sliders.size());++i)
        if (ui_.sliders[i].contains(p)) return {band,i};
    for (int i=0;i<static_cast<int>(ui_.eqChoices.size());++i)
        if (ui_.eqChoices[i].contains(p)) return {eqPreset,i};
    for (int i=0;i<ui_.eqPageSize;++i) {
        int index=eqPage_*ui_.eqPageSize+i;
        if (index>=static_cast<int>(lib_.userPresets.size())) break;
        if (ui_.eqTags[i].contains(p)) return {eqUser,index};
    }
    if (eqPage_>0 && ui_.eqPrevBtn.contains(p)) return {eqPrev};
    if (eqPage_<lastEqPage() && ui_.eqNextBtn.contains(p)) return {eqNext};
    if (ui_.eqSaveBtn.contains(p)) return {eqSave};
    if (ui_.eqSaveAsBtn.contains(p)) return {eqSaveAs};
    if (lib_.currentPreset()) {
        if (ui_.eqRenameBtn.contains(p)) return {eqRename};
        if (ui_.eqDeleteBtn.contains(p)) return {eqDelete};
    }
    return {panelBody};
}

void App::eqClick(Hit button) {
    using enum Control;
    auto selected=lib_.currentPreset();
    int i=button.index;
    switch (button.control) {
    case eqCount: changeEqCount(i); return;
    case eqPreset:
        if (i>=0 && i<static_cast<int>(std::size(presets)) &&
            setBands(presets[i].gains.resample(lib_.gains.size()))) {
            auto& source=lib_.eqSource();
            if (presets[i].gains.size()==lib_.gains.size()) source.reset();
            else source=presets[i].gains;
            lib_.selectedPreset=-1;
            SetTimer(window_,cacheTimer,1200,nullptr);
        }
        break;
    case eqUser:
        if (i>=0 && i<static_cast<int>(lib_.userPresets.size()) && setBands(lib_.userPresets[i].gains)) {
            lib_.eqSource().reset();
            lib_.selectedPreset=i;
            eqPage_=i/ui_.eqPageSize;
            SetTimer(window_,cacheTimer,1200,nullptr);
        }
        break;
    case eqPrev: changeEqPage(-1);break;
    case eqNext: changeEqPage(1);break;
    case eqSave:
        if (selected) {commitPreset(Action::savePreset);return;}
        [[fallthrough]];
    case eqSaveAs: {
        popup_={};
        popup_.action=Action::newPreset;
        popup_.title=selected || button.control==eqSaveAs?L"另存为新预设":L"保存均衡器预设";
        std::wstring name=selected?selected->name+L" 副本":L"";
        for (int n=1;name.size()>80 || !lib_.presetNameAvailable(name);++n)
            name=L"自定义 "+std::to_wstring(n);
        openPanel(Panel::edit);
        startEditor(std::move(name));
        break;
    }
    case eqRename:
        if (!selected) return;
        popup_={};
        popup_.action=Action::renamePreset;
        popup_.title=L"重命名预设";
        openPanel(Panel::edit);
        startEditor(selected->name);
        break;
    case eqDelete:
        if (!selected) return;
        popup_={};
        popup_.action=Action::deletePreset;
        popup_.title=L"删除均衡器预设？";
        popup_.message=L"「"+selected->name+L"」";
        openPanel(Panel::confirm);
        break;
    default:return;
    }
    refresh();
}

void App::commitPreset(Action action) {
    auto& saved=lib_.userPresets;
    int index=lib_.selectedPreset;
    if (action!=Action::newPreset && !lib_.currentPreset()) return;
    std::wstring name;
    if (action==Action::newPreset || action==Action::renamePreset) {
        name=editorText();
        if (!lib_.presetNameAvailable(name,action==Action::renamePreset?index:-1)) {
            toast(name.empty()?L"请输入预设名称":L"这个名称已被使用，请换一个名称");
            SetFocus(edit_);
            SendMessageW(edit_,EM_SETSEL,0,-1);
            return;
        }
    }

    // A preview modifies only the live curve. Update a named copy explicitly
    // and keep the previous copy if the portable playlist cannot be written.
    auto previous=saved;
    // Preset indices move on deletion. Retain each album's exact curve
    // and roll back the affected references if the playlist write fails.
    std::vector<std::pair<PlaybackSettings*,int>> remapped;
    switch (action) {
    case Action::savePreset: saved[index].gains=lib_.gains;break;
    case Action::newPreset:
        saved.push_back({std::move(name),lib_.gains});
        lib_.selectedPreset=static_cast<int>(saved.size())-1;
        break;
    case Action::renamePreset: saved[index].name=std::move(name);break;
    case Action::deletePreset: {
        auto remap=[&](Playlist& list) {
            if (!list.savedPlayback || list.savedPlayback->selectedPreset<index) return;
            auto& settings=*list.savedPlayback;
            remapped.emplace_back(&settings,settings.selectedPreset);
            settings.selectedPreset=settings.selectedPreset==index?-1:settings.selectedPreset-1;
        };
        remap(lib_.singles);
        for (auto& list:lib_.groups) remap(list);
        saved.erase(saved.begin()+index);
        lib_.selectedPreset=-1;
        break;
    }
    default:return;
    }
    const bool committed=action==Action::newPreset || action==Action::savePreset;
    const auto source=lib_.eqSource();
    if (committed) lib_.eqSource().reset();
    if (!saveSession()) {
        saved=std::move(previous);
        lib_.selectedPreset=index;
        if (committed) lib_.eqSource()=source;
        for (auto [settings,original]:remapped) settings->selectedPreset=original;
        toast(L"无法保存预设，请检查播放列表的写入权限");
        return;
    }
    notice_.clear();
    if (panel_!=Panel::eq) openPanel(Panel::eq);
    else changeEqPage(index/ui_.eqPageSize-eqPage_);
    if (IsWindowVisible(panelHost())) SetFocus(panelHost());
    refresh();
}

void App::drawEqualizer() {
    using enum Control;
    constexpr auto center=Align::center;
    const auto& t=palette();
    const auto& r=ui_.panel;
    const bool slim=r.width()<280;
    auto selected=lib_.currentPreset();
    const int count=lib_.gains.size();
    g_.text(L"Hz / dB",{r.left+86,r.top+7,r.left+150,r.top+48},12,t.secondary);
    if (r.width()>=344)
        g_.text(L"双击滑杆归零",{r.left+200,r.top+7,r.right-57,r.top+48},12,t.secondary,400,Align::right);
    const auto& first=ui_.eqCounts.front();
    const auto& endButton=ui_.eqCounts.back();
    if (!slim) g_.text(L"频段",{first.left-37,first.top,first.left-5,first.bottom},13,t.secondary,500);
    g_.fill({first.left-2,first.top-2,endButton.right+2,endButton.bottom+2},t.hover,10);
    for (int i=Bands::minimum;i<=Bands::maximum;++i) {
        const auto b=ui_.eqCounts[i-Bands::minimum];
        const bool current=i==count, hot=hover_==Hit{eqCount,i};
        if (current || hot) g_.fill(b.inset(1),current?t.accent:t.light,8);
        g_.text(std::to_wstring(i),b,13,current?onAccent():hot?t.accent:t.ink,current?700:500,center);
    }
    for (int level:{-12,-6,0,6,12}) {
        const auto& rail=ui_.sliders.front();
        auto y=rail.cy()-level*rail.height()/24;
        g_.fill({r.left+(slim?10:48),y-.5f,r.right-(slim?10:24),y+.5f},t.rail,0,level?.35f:.9f);
        if (!slim && level%12==0) g_.text(level?std::format(L"{:+}",level):L"0",
                                  box(r.left+25,y,32,24),11,t.secondary,500,center);
    }
    for (int i=0;i<count;++i) {
        auto b=ui_.sliders[i];
        auto db=lib_.gains[i];
        bool hot=hover_==Hit{band,i} || pressed_==Hit{band,i};
        const bool thin=b.width()<32;
        g_.text(db?std::format(L"{:+}",db):L"0",box(b.cx(),b.top-22,b.width()+2,24),
                b.width()<18?8.f:thin?10.f:13.f,db?t.accent:t.secondary,600,center);
        drawVertical(b,(db+12)/24.,hot,true);
        const int hz=lib_.gains.frequency(i);
        auto label=hz<1000?std::to_wstring(hz):std::format(L"{}k",hz/1000.);
        auto caption=thin?box(b.cx(),b.bottom+13+14*(i%2),2*b.width(),14):box(b.cx(),b.bottom+20,b.width(),24);
        g_.text(label,caption,thin?11.f:13.f,t.ink,500,center);
    }
    bool builtIn=false;
    for (int i=0;i<static_cast<int>(std::size(presets));++i) {
        auto b=ui_.eqChoices[i];
        bool active=!selected && lib_.gains==presets[i].gains.resample(count);
        builtIn|=active;
        g_.fill(b,active?t.accent:hover_==Hit{eqPreset,i}?t.light:t.hover,8);
        g_.text(presets[i].name,b,13,active?onAccent():t.ink,500,center);
    }

    float y=ui_.eqSaveBtn.cy();
    const float divider=(ui_.eqChoices.back().bottom+ui_.eqSaveBtn.top)*.5f;
    g_.fill({r.left+22,divider,r.right-22,divider+1},t.rail,0,.7f);
    const bool dirty=selected && lib_.gains!=selected->gains;
    const auto end=ui_.eqRenameBtn.left-2;
    const bool shortStatus=dirty && end<r.left+135;
    if (!selected || end>=r.left+82)
        g_.text(shortStatus?L"已修改":L"我的预设",{r.left+(slim?12:20),y-16,r.left+94,y+16},slim?13.f:15.f,
                shortStatus?t.accent:t.ink,600);
    auto button=[&](Rect b,Control c,const wchar_t* label,Color ink) {
        bool hot=hover_.control==c;
        if (c==eqSave) g_.fill(b,hot?t.hot:t.accent,9);
        else if (c==eqSaveAs) g_.fill(b,hot?t.rail:t.light,9);
        else if (hot) g_.fill(b,t.hover,9);
        g_.text(label,b,13,ink,c==eqSave?600:500,center);
    };
    if (selected) {
        if (end>=r.left+135)
            g_.text(dirty?L"已修改":L"已保存",{r.left+95,y-15,r.left+137,y+15},12,
                    dirty?t.accent:t.secondary,500);
        if (end>=r.left+192)
            g_.text(selected->name,{r.left+144,y-15,end,y+15},13,t.accent,600);
        button(ui_.eqRenameBtn,eqRename,L"重命名",t.secondary);
        button(ui_.eqDeleteBtn,eqDelete,L"删除",t.dark()?0xFF92A1:0xBC4054);
    } else if (!builtIn && !slim) {
        g_.text(L"未保存",{r.left+90,y-15,ui_.eqSaveAsBtn.left-4,y+15},12,t.accent,500);
    }
    button(ui_.eqSaveAsBtn,eqSaveAs,L"另存为",t.accent);
    button(ui_.eqSaveBtn,eqSave,L"保存",onAccent());
    const auto& list=lib_.userPresets;
    if (list.empty()) {
        g_.text(slim?L"点击「保存」为预设命名":L"调好音效后，点击「保存」为预设命名。",
                {r.left+22,r.bottom-60,r.right-22,r.bottom-12},
                13,t.secondary);
        return;
    }
    for (int i=0;i<ui_.eqPageSize;++i) {
        const int index=eqPage_*ui_.eqPageSize+i;
        if (index>=static_cast<int>(list.size())) break;
        auto b=ui_.eqTags[i];
        bool active=lib_.selectedPreset==index;
        bool hot=hover_==Hit{eqUser,index};
        g_.fill(b,active || hot?t.light:t.hover,16);
        if (active) g_.outline(b.inset(.5f),t.accent,16,1.35f);
        g_.text(list[index].name,{b.left+10,b.top,b.right-10,b.bottom},13,
                active?t.accent:t.ink,active?600:500,center);
    }
    if (int last=lastEqPage()) {
        auto arrow=[&](Rect b,Control c,float sign,bool enabled) {
            bool hot=hover_.control==c;
            if (hot) g_.fill(b,t.light,8);
            float x=b.cx(),cy=b.cy();
            g_.path({{x-2*sign,cy-5},{x+3*sign,cy},{x-2*sign,cy+5}},enabled?(hot?t.accent:t.secondary):t.rail,1.7f);
        };
        arrow(ui_.eqPrevBtn,eqPrev,-1,eqPage_>0);
        arrow(ui_.eqNextBtn,eqNext,1,eqPage_<last);
        const auto& b=ui_.eqPrevBtn;
        g_.text(std::format(L"{}/{}",eqPage_+1,last+1),{b.right,b.top,ui_.eqNextBtn.left,b.bottom},
                12,t.secondary,500,center);
    }
}
