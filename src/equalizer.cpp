#include "app.h"
#include "eq_curve.h"
#include <algorithm>
#include <cmath>

static Bands presetCurve(int index,const Bands& current) {
    auto curve=presets[index].gains;
    curve.cubicSpline=current.cubicSpline;
    curve.mode=current.mode;
    return curve;
}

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
    if (ui_.eqModes[0].contains(p)) return {eqSliders};
    if (ui_.eqModes[1].contains(p)) return {eqCurve};
    for (int i=0;i<2;++i) if (ui_.eqInterpolationTabs[i].contains(p)) return {eqInterpolation,i};
    for (int i=0;i<3;++i) if (ui_.eqFilterTabs[i].contains(p)) return {eqFilter,i};
    if (eqCurveMode_) {
        const auto target=curveHit(p);
        if (target.control!=none) return target;
    } else {
        for (int i=0;i<static_cast<int>(ui_.eqCounts.size());++i)
            if (ui_.eqCounts[i].contains(p)) return {eqCount,Bands::minimum+i};
        for (int i=0;i<static_cast<int>(ui_.sliders.size());++i) {
            if (ui_.sliders[i].contains(p)) return {band,i};
            if (ui_.frequencyBox(i).contains(p)) return {eqFrequency,i};
        }
    }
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

void App::restoreEqEdit(const EqEdit& edit) {
    if (edit.album==lib_.activeId && setBands(edit.before)) lib_.eqSource()=edit.source;
}

void App::updateFrequency() {
    auto& edit=*frequencyEdit_;
    edit.invalid=true;
    int hz=0;
    for (wchar_t ch:editorText()) {
        if (ch<L'0' || ch>L'9') return;
        hz=hz*10+(ch-L'0');
        if (hz>Bands::maxHz) return;
    }
    auto next=lib_.gains;
    if (!next.setFrequency(edit.index,hz)) return;
    if (next!=lib_.gains && !setBands(next)) return;
    edit.invalid=false;
}

void App::finishFrequency(bool cancel) {
    if (!frequencyEdit_) return;
    const auto edit=*frequencyEdit_;
    frequencyEdit_.reset();
    closeEditor();
    if (cancel || edit.invalid) restoreEqEdit(edit);
    else if (edit.album==lib_.activeId && lib_.gains==edit.before) lib_.eqSource()=edit.source;
    refresh();
}

void App::eqClick(Hit button) {
    using enum Control;
    if (editingFrequency()) finishFrequency(false);
    auto selected=lib_.currentPreset();
    int i=button.index;
    auto startDialog=[&](Action action) {
        popup_={};
        popup_.action=action;
        popup_.preset=Popup::PresetTarget{lib_.activeId,lib_.selectedPreset,selected?selected->name:L"",lib_.gains};
    };
    switch (button.control) {
    case eqCount: changeEqCount(i); return;
    case eqSliders:
    case eqCurve:
        if (eqCurveMode_==(button.control==eqCurve)) return;
        eqCurveMode_=button.control==eqCurve;
        layout();
        hover_=cursorHit();
        showTip_=false;
        break;
    case eqInterpolation:
    case eqFilter: {
        auto curve=lib_.gains;
        auto source=lib_.eqSource();
        if (button.control==eqFilter) {
            if (i<0 || i>2) return;
            curve.mode=static_cast<EqMode>(i);
        } else curve.cubicSpline=i==1;
        if (source) {
            source->mode=curve.mode;
            source->cubicSpline=curve.cubicSpline;
        }
        if (setBands(curve)) lib_.eqSource()=source;
        return;
    }
    case eqLeft: eqSelected_=(eqSelected_+lib_.gains.size()-1)%lib_.gains.size();break;
    case eqRight: eqSelected_=(eqSelected_+1)%lib_.gains.size();break;
    case eqFrequency:
        if (i<0 || i>=lib_.gains.size()) return;
        eqSelected_=i;
        frequencyEdit_=EqEdit{i,lib_.activeId,lib_.gains,lib_.eqSource()};
        showTip_=false;
        startEditor(std::to_wstring(lib_.gains.frequency(i)));
        if (!edit_) frequencyEdit_.reset();
        break;
    case eqPreset: {
        if (i<0 || i>=static_cast<int>(std::size(presets))) return;
        const auto preset=presetCurve(i,lib_.gains);
        if (setBands(preset.resample(lib_.gains.size()))) {
            auto& source=lib_.eqSource();
            if (preset.size()==lib_.gains.size()) source.reset();
            else source=preset;
            lib_.selectedPreset=-1;
            SetTimer(window_,cacheTimer,1200,nullptr);
        }
        break;
    }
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
        startDialog(Action::newPreset);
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
        startDialog(Action::renamePreset);
        popup_.title=L"重命名预设";
        openPanel(Panel::edit);
        startEditor(selected->name);
        break;
    case eqDelete:
        if (!selected) return;
        startDialog(Action::deletePreset);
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
    const int index=lib_.selectedPreset;
    if (action!=Action::savePreset) {
        const auto& target=popup_.preset;
        const auto current=lib_.currentPreset();
        if (!target || target->album!=lib_.activeId || target->index!=index ||
            (action!=Action::newPreset && (!current || current->name!=target->name))) {
            cancelPopup();
            toast(L"专辑或预设已切换，操作已取消");
            return;
        }
    }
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
        saved.push_back({std::move(name),popup_.preset->gains});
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
    const auto tabs=ui_.eqModes;
    g_.fill({tabs[0].left,tabs[0].top,tabs[1].right,tabs[1].bottom},t.hover,9);
    for (int i=0;i<2;++i) {
        const bool active=eqCurveMode_==bool(i);
        if (active || hover_.control==(i?eqCurve:eqSliders)) g_.fill(tabs[i].inset(1),active?t.accent:t.light,8);
        g_.text(i?L"曲线":L"滑杆",tabs[i],slim?12.f:13.f,active?onAccent():t.ink,active?600:400,center);
    }
    const auto interpolation=ui_.eqInterpolationTabs;
    const auto linear=interpolation[0],spline=interpolation[1];
    const float font=spline.width()<54?10.f:linear.height()<24?11.f:12.f;
    g_.fill({linear.left,linear.top,spline.right,spline.bottom},t.hover,7);
    for (int i=0;i<2;++i) {
        const bool active=lib_.gains.cubicSpline==bool(i);
        if (active || hover_==Hit{eqInterpolation,i})
            g_.fill(interpolation[i].inset(1),active?t.accent:t.light,6);
        g_.text(i?L"立方样条":L"线性",interpolation[i],font,active?onAccent():t.ink,active?600:400,center);
    }
    if (eqCurveMode_) drawEqCurve();
    else {
        const bool extraRow=linear.top>=tabs[0].bottom;
        if (extraRow) g_.text(L"插值方式",{linear.left-60,linear.top,linear.left-6,linear.bottom},11,t.secondary,500,Align::right);
        const float headingEnd=extraRow?tabs[0].left:linear.left;
        if (headingEnd>r.left+152)
            g_.text(L"Hz / dB",{r.left+86,r.top+7,r.left+150,r.top+48},12,t.secondary);
        if (headingEnd>r.left+240)
            g_.text(L"双击滑杆归零",{r.left+148,r.top+7,headingEnd-12,r.top+48},12,t.secondary,400,Align::right);
        drawEqSliders();
    }
    const auto filters=ui_.eqFilterTabs;
    if (!slim) g_.text(L"滤波方式",{filters[0].left-64,filters[0].top,filters[0].left-8,filters[0].bottom},
                       12,t.secondary,500,Align::right);
    g_.fill({filters[0].left,filters[0].top,filters[2].right,filters[2].bottom},t.hover,8);
    constexpr const wchar_t* names[]{L"IIR 拟合",L"最小相位 FIR",L"多段级联"};
    for (int i=0;i<3;++i) {
        const bool active=static_cast<int>(lib_.gains.mode)==i;
        if (active || hover_==Hit{eqFilter,i})
            g_.fill(filters[i].inset(1),active?t.accent:t.light,7);
        g_.text(names[i],filters[i],slim?10.f:filters[i].height()<24?11.f:13.f,
                active?onAccent():t.ink,active?600:400,center);
    }
    bool builtIn=false;
    for (int i=0;i<static_cast<int>(std::size(presets));++i) {
        auto b=ui_.eqChoices[i];
        bool active=!selected && lib_.gains==presetCurve(i,lib_.gains).resample(count);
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
        button(ui_.eqDeleteBtn,eqDelete,L"删除",t.error());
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
        g_.text(std::to_wstring(eqPage_+1)+L"/"+std::to_wstring(last+1),{b.right,b.top,ui_.eqNextBtn.left,b.bottom},
                12,t.secondary,500,center);
    }
}

void App::drawEqSliders() {
    using enum Control;
    constexpr auto center=Align::center;
    const auto& t=palette();
    const auto& r=ui_.panel;
    const bool slim=r.width()<280;
    const int count=lib_.gains.size();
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
    const auto& rail=ui_.sliders.front();
    for (int level:{-12,-6,-3,0,3,6,12}) {
        const auto y=EqPlot::gainY(rail,level);
        g_.fill({r.left+(slim?10:48),y-.5f,r.right-(slim?10:24),y+.5f},t.rail,0,level?.35f:.9f);
        if (!slim && (level%12==0 || rail.height()>=100 || (level%6==0 && rail.height()>=54)))
            g_.text(gainLabel(level),
                                  box(r.left+25,y,32,24),11,t.secondary,500,center);
    }
    std::array<Point,Bands::maximum> handles{};
    auto anchors=std::span(handles).first(count);
    for (int i=0;i<count;++i)
        anchors[i]={ui_.sliders[i].cx(),EqPlot::gainY(rail,lib_.gains[i])};
    const EqGainPath path(rail,anchors,GainCurve(lib_.gains));
    g_.path(path.betweenAnchors(),t.accent,1.2f);
    const float labelY=std::max(rail.top-22,first.bottom+12);
    for (int i=0;i<count;++i) {
        auto b=ui_.sliders[i];
        auto db=lib_.gains[i];
        bool hot=hover_==Hit{band,i} || pressed_==Hit{band,i};
        const bool thin=b.width()<32;
        g_.text(gainLabel(db),box(b.cx(),labelY,b.width()+2,24),
                b.width()<18?8.f:thin?10.f:13.f,db?t.accent:t.secondary,600,center);
        drawVertical(b,(db+12)/24.,hot,true);
        if (editingFrequency() && frequencyEdit_->index==i) continue;
        const int hz=lib_.gains.frequency(i);
        auto label=hz>=1000 && hz%10==0?kiloLabel(hz)+L"k":std::to_wstring(hz);
        auto caption=ui_.frequencyBox(i);
        if (label.size()>5) label=std::to_wstring(hz);
        const float font=std::min(thin?11.f:13.f,std::floor(caption.width()/(.6f*label.size())));
        const bool editing=hover_==Hit{eqFrequency,i};
        if (editing) {
            g_.fill(caption,t.light,6);
            const bool fits=caption.width()>=font*.6f*label.size()+18;
            g_.icon(Icon::edit,fits?caption.right-10:caption.cx(),caption.cy(),thin?13.f:15.f,t.accent);
            if (!fits) continue;
            caption.right-=16;
        }
        g_.text(label,caption,font,editing?t.accent:t.ink,500,center);
    }
    if (editingFrequency()) {
        const auto& edit=*frequencyEdit_;
        const auto b=ui_.editBox;
        const auto ink=edit.invalid?t.error():t.accent;
        g_.fill(b,t.hover,6);
        g_.outline(b,ink,6,1.4f);
        if (edit_ && !IsWindowVisible(edit_)) g_.text(editorText(),b,12,edit.invalid?ink:t.ink,400,center);
        const auto [low,high]=lib_.gains.frequencyRange(edit.index);
        const auto hint=box(std::clamp(b.cx(),r.left+77,r.right-77),b.top-17,142,24);
        g_.fill(hint,t.paper,7);
        g_.outline(hint,t.rail,7);
        g_.text(std::to_wstring(low)+L"–"+std::to_wstring(high)+L" Hz · 整数",hint,11,ink,500,center);
    }
}
