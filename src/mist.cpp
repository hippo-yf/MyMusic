#include "graphics.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <random>
#if defined(_M_X64)
#include <emmintrin.h>
#endif

namespace {
// Shape a panorama two panes wide. Rounded crowns share a low, wide
// base. The wind can bring in a new bank without wrapping the visible pane.
constexpr int mistWidth=MistField::viewWidth,mistHeight=MistField::viewHeight;
constexpr int skyWidth=mistWidth*2,skyHeight=MistField::height;
float sampleCloud(const std::vector<float>& sky,float x,float y) {
    y=std::clamp(y,0.f,float(skyHeight-1));
    const int left=int(x)%skyWidth,right=(left+1)%skyWidth;
    const int top=int(y)*skyWidth,bottom=std::min(int(y)+1,skyHeight-1)*skyWidth;
    const float fx=x-int(x),fy=y-int(y);
    const float a=sky[top+left]+fx*(sky[top+right]-sky[top+left]);
    const float b=sky[bottom+left]+fx*(sky[bottom+right]-sky[bottom+left]);
    return a+fy*(b-a);
}

std::vector<float> makeClouds() {
    std::vector<float> sky(skyWidth*skyHeight);
    std::mt19937 rng(681);
    auto random=[&] {return float(rng()%65536)/32768.f-1;};
    auto smooth=[](float x){x=std::clamp(x,0.f,1.f);return x*x*(3-2*x);};
    auto puff=[&](float cx,float cy,float rx,float ry,float opacity) {
        cy+=MistField::margin;
        const int end=std::min(skyHeight,int(cy+1.25f*ry+1));
        for (int y=std::max(0,int(cy-1.25f*ry));y<end;++y) {
            const float v=(y-cy)/ry;
            for (int x=int(cx-1.25f*rx);x<=cx+1.25f*rx;++x) {
                const float u=(x-cx)/rx;
                const float z=1-u*u-v*v;
                if (z<=-.48f) continue;
                // A broad light from above and to the left, a softer belly.
                const float lit=.39f+.38f*std::sqrt(std::max(0.f,z))-.24f*v-.11f*u;
                auto& pixel=sky[y*skyWidth+(x+skyWidth)%skyWidth];
                const float face=lit*opacity;
                pixel=std::lerp(pixel,face,smooth((z+.34f)/.72f)*(pixel>face?.16f:1.f));
            }
        }
    };
    struct Bank {float x,base,span,rise,opacity;std::array<float,5> crown;};
    constexpr Bank banks[]={
        {279, 26,34,14,.38f,{.26f,.44f,.85f,.68f,.28f}},
        {104, 44,62,36,.92f,{.35f,.69f,.54f,1.f,.48f}},
        {209, 39,48,26,.71f,{.41f,.96f,.71f,.47f,.23f}},
        {243, 78,38,16,.46f,{.25f,.65f,.94f,.51f,.32f}},
        { 17, 99,57,35,.86f,{.20f,.47f,.98f,.81f,.39f}},
        {168,111,59,31,.78f,{.35f,.81f,.67f,.88f,.36f}},
        { 44,137,36,13,.32f,{.28f,.65f,.47f,.90f,.21f}},
        {116,161,63,40,.94f,{.35f,.56f,.98f,.59f,.48f}},
        {240,156,57,36,.81f,{.33f,.92f,.83f,.38f,.24f}},
        {  8,197,71,32,.68f,{.49f,.63f,.74f,.96f,.45f}},
        {180,202,54,35,.63f,{.38f,.82f,.66f,.74f,.28f}},
        { 65, -6,57,22,.56f,{.24f,.74f,.95f,.62f,.36f}},
        {212, -7,69,24,.68f,{.48f,.73f,.52f,.96f,.43f}},
        { 94,228,60,22,.60f,{.38f,.84f,.99f,.61f,.29f}},
        {254,231,65,25,.58f,{.35f,.69f,.78f,.98f,.52f}}
    };
    for (const auto& [x,y,w,h,alpha,crown]:banks) {
        puff(x,y-h*.06f,w,h*.18f,alpha*.74f);
        // Overlapping lobes in two depths give the cloud a single silhouette.
        for (int i=-2;i<=2;++i) {
            const float u=i*.34f+.035f*random();
            const float tall=crown[i+2];
            const float radius=h*tall*.56f;
            const float edge=w*(.17f+.14f*tall);
            puff(x+w*u,y-radius*.86f,edge,radius,alpha);
            if (tall>.45f) {
                const float side=random()<0?-1.f:1.f;
                puff(x+w*u+side*edge*.70f,y-radius*(1.16f+.23f*random()),.59f*edge,.52f*radius,alpha*.91f);
            }
        }
        for (int i=-2;i<=2;++i) {
            const float u=i*.36f+.08f*random();
            const float radius=h*(.18f+.08f*random())*(1-.42f*std::abs(u));
            puff(x+w*u,y-radius*.83f,w*(.24f+.06f*random()),radius,alpha*(.81f+.14f*random()));
        }
    }
    // Subtle, continuous surface variation breaks up the geometric edges.
    std::array<float,64*64> grid;
    for (auto& v:grid) v=random();
    auto noise=[&](int x,int y,int scale) {
        // Keep the surface noise anchored to the viewport.
        y+=64*scale-MistField::margin;
        const int w=skyWidth/scale;
        const int i=x/scale,j=y/scale;
        const float u=smooth(float(x)/scale-i),v=smooth(float(y)/scale-j);
        auto at=[&](int a,int b){return grid[(b&63)*64+(a%w)];};
        return std::lerp(std::lerp(at(i,j),at(i+1,j),u),std::lerp(at(i,j+1),at(i+1,j+1),u),v);
    };
    std::vector<float> result(sky.size());
    for (int y=0;y<skyHeight;++y) for (int x=0;x<skyWidth;++x) {
        const float broad=noise(x,y,24),fine=noise(x,y,6);
        const float px=x+skyWidth+3.5f*broad+1.2f*fine;
        const float py=y+2.3f*noise(x,y+98,16)+.7f*noise(x,y+88,8);
        result[y*skyWidth+x]=std::clamp(sampleCloud(sky,px,py)*(1+.09f*broad+.055f*fine),0.f,1.f);
    }
    return result;
}

// A soft elliptical obstacle diverts a horizontal flow around the reading
// area. Use the derivatives of a smooth stream function, so the two streams
// rejoin downstream. All terms vanish at the edge of the ellipse.
struct CloudFlow {float horizontal=1,vertical{},lag{},bend{};};
struct CloudObstacle {
    float x,y,rx,ry,strength;
    void deflect(int px,int py,CloudFlow& flow) const {
        const float v=(py-y)/ry;
        if (std::abs(v)>=1) return;
        const float u=(px-x)/rx;
        const float r=1-u*u-v*v;
        if (r<=0) return;
        const float k=strength*r*r;
        flow.horizontal-=k*(r-6*v*v);
        flow.vertical-=6*k*u*v*ry/rx;
        flow.lag+=k*r;
        flow.bend-=k*r*(py-y);
    }
};

CloudFlow flowAt(int x,int y) {
    constexpr CloudObstacle lyrics{.5f*mistWidth,.495f*mistHeight,.46f*mistWidth,.20f*mistHeight,.52f};
    constexpr CloudObstacle controls{.84f*mistWidth,.03f*mistHeight,.30f*mistWidth,.13f*mistHeight,.32f};
    CloudFlow flow;
    lyrics.deflect(x-MistField::margin,y-MistField::margin,flow);
    controls.deflect(x-MistField::margin,y-MistField::margin,flow);
    return flow;
}

void transportMist(const MistField& field,std::vector<float>& out) {
    constexpr int w=MistField::width,h=MistField::height;
    constexpr int pad=MistField::margin;
    static const auto clouds=makeClouds();
    // The two obstacles are stationary. Store only rows that bend the wind.
    static const auto deflection=[] {
        std::array<std::vector<Point>,h> rows;
        for (int y=1;y<h-1;++y) for (int x=1;x<w-1;++x) {
            const auto f=flowAt(x,y);
            if (f.horizontal==1 && f.vertical==0) continue;
            if (rows[y].empty()) rows[y].resize(w,{1,0});
            rows[y][x]={f.horizontal,f.vertical};
        }
        return rows;
    }();
    static constexpr auto straight=[] {
        std::array<Point,w> row{};
        row.fill({1,0});
        return row;
    }();
    const auto& in=field.current;
    const double time=double(field.frame)*MistField::step;
    const double a=(field.seed&65535)*.0000958738,b=(field.seed>>16)*.0000958738;
    // Only the far perimeter supplies fresh air. Ejected clouds can travel
    // outside the viewport without wrapping to the opposite edge.
    const double gust=a+time*.14;
    const float travel=float(std::fmod(2.25*time+3.8*(std::sin(gust)-std::sin(a)),skyWidth));
    const float wind=2.25f+.532f*float(std::cos(gust));
    const float lift=float(1.9*(std::sin(b+.12*time)-std::sin(b)));
    std::array<float,w> rise{};
    for (int x=0;x<w;++x) {
        const double phase=b-3.2*(x-pad)/mistWidth;
        rise[x]=float(.228*std::cos(phase+.12*time));
    }
    for (int y=0;y<h;++y) {
        const double phase=b+6.5*(y-pad)/mistHeight;
        const float shear=float(2.5*(std::sin(phase+.09*time)-std::sin(phase)));
        const float speed=wind+float(.225*std::cos(phase+.09*time));
        const int base=y*w,above=base-w,below=base+w;
        auto inlet=[&](int x) {
            const auto flow=flowAt(x,y);
            const float px=x-pad+2*skyWidth-travel-shear+4*flow.lag;
            const float py=y-lift+.56f*flow.bend;
            out[base+x]=sampleCloud(clouds,px,py)*(1-.44f*flow.lag);
        };
        if (in.empty() || !y || y==h-1) {
            for (int x=0;x<w;++x) inlet(x);
            continue;
        }
        inlet(0);
        inlet(w-1);
        const auto* flow=deflection[y].empty()?straight.data():deflection[y].data();
        for (int x=1;x<w-1;++x) {
            // Advect the actual density, then apply the five-point Laplacian.
            // This continues unchanged after the lyric velocity decays to zero.
            const float dx=MistField::step*speed*flow[x].x;
            const float dy=MistField::step*(speed*flow[x].y+rise[x]);
            const int k=base+x,other=(dy>0?above:below)+x;
            const float nearRow=in[k]+dx*(in[k-1]-in[k]);
            const float farRow=in[other]+dx*(in[other-1]-in[other]);
            const float moved=nearRow+std::abs(dy)*(farRow-nearRow);
            constexpr float diffusion=.16f; // grid cells squared per second
            const float laplacian=in[k-1]+in[k+1]+in[above+x]+in[below+x]-4*in[k];
            out[k]=moved+MistField::step*diffusion*laplacian;
        }
    }
}

const std::vector<float>& mistSource() {
    static const auto initial=[] {
        std::vector<float> frame(MistField::width*MistField::height);
        transportMist(MistField{},frame);
        return frame;
    }();
    return initial;
}

constexpr float minMotion=1.e-4f;

// Bilinear backtracing with a second-order correction. Repeated interpolation
// would otherwise erase edges much faster than the actual diffusion. Bound
// the result by the four surrounding densities so no new extrema appear.
void driftCell(const float* current,const float* next,float& out,float& outNext,float x,float y) {
    constexpr int w=MistField::width,h=MistField::height;
    x=std::clamp(x,0.f,float(w-1));
    y=std::clamp(y,0.f,float(h-1));
    const int a=std::min(w-2,int(x)),b=std::min(h-2,int(y));
    const float u=x-a,v=y-b;
    const int i=b*w+a;
    const int c=i+(u>.5f)+(v>.5f)*w;
    const float cu=u*(1-u),cv=v*(1-v);
    const bool edge=!a || !b || a>=w-2 || b>=h-2;
    // Both animation endpoints have the same footprint and weights.
    auto sample=[&](const float* in) {
        const float top=in[i]+u*(in[i+1]-in[i]);
        const float bottom=in[i+w]+u*(in[i+w+1]-in[i+w]);
        const float value=top+v*(bottom-top);
        if (edge) return value;
        const float xx=in[c-1]+in[c+1]-2*in[c],yy=in[c-w]+in[c+w]-2*in[c];
        const float correction=.5f*(cu*xx+cv*yy);
        const float lo=std::min(std::min(in[i],in[i+1]),std::min(in[i+w],in[i+w+1]));
        const float hi=std::max(std::max(in[i],in[i+1]),std::max(in[i+w],in[i+w+1]));
        return std::clamp(value-correction,lo,hi);
    };
    out=sample(current);
    outNext=sample(next);
}

#if defined(_M_X64)
// For small displacements in one quadrant the four interpolation stencils
// are consecutive in memory, with the correction centred on the output cell.
// At flow reversals, large displacements and boundaries use driftCell.
bool driftFour(const MistField& field,int x,int y,__m128 dx,__m128 dy,float* out,float* outNext) {
    constexpr int w=MistField::width,h=MistField::height;
    const auto ax=_mm_andnot_ps(_mm_set1_ps(-0.f),dx),ay=_mm_andnot_ps(_mm_set1_ps(-0.f),dy);
    const int idle=_mm_movemask_ps(_mm_cmplt_ps(_mm_add_ps(ax,ay),_mm_set1_ps(minMotion)));
    if (idle==15) return true;
    if (idle || x<2 || x+3>=w-2 || y<2 || y>=h-2) return false;
    // Leave room for coordinate rounding at the half-cell tie.
    if (_mm_movemask_ps(_mm_cmpge_ps(_mm_max_ps(ax,ay),_mm_set1_ps(.49f)))) return false;

    // Round the departure positions just as the single-cell sampler does.
    const auto xs=_mm_setr_ps(float(x),float(x+1),float(x+2),float(x+3)),ys=_mm_set1_ps(float(y));
    auto u=_mm_sub_ps(_mm_sub_ps(xs,dx),xs),v=_mm_sub_ps(_mm_sub_ps(ys,dy),ys);
    const int left=_mm_movemask_ps(u),up=_mm_movemask_ps(v);
    if ((left && left!=15) || (up && up!=15)) return false;
    const auto one=_mm_set1_ps(1.f);
    if (left) u=_mm_add_ps(u,one);
    if (up) v=_mm_add_ps(v,one);
    const auto cu=_mm_mul_ps(u,_mm_sub_ps(one,u)),cv=_mm_mul_ps(v,_mm_sub_ps(one,v));
    const int c=y*w+x,i=c-(left!=0)-(up?w:0);
    auto sample=[&](const float* in,float* dest) {
        const auto a=_mm_loadu_ps(in+i),b=_mm_loadu_ps(in+i+1);
        const auto d=_mm_loadu_ps(in+i+w),e=_mm_loadu_ps(in+i+w+1);
        const auto top=_mm_add_ps(a,_mm_mul_ps(u,_mm_sub_ps(b,a)));
        const auto bottom=_mm_add_ps(d,_mm_mul_ps(u,_mm_sub_ps(e,d)));
        const auto value=_mm_add_ps(top,_mm_mul_ps(v,_mm_sub_ps(bottom,top)));
        const auto twice=_mm_mul_ps(_mm_set1_ps(2.f),_mm_loadu_ps(in+c));
        const auto xx=_mm_sub_ps(_mm_add_ps(_mm_loadu_ps(in+c-1),_mm_loadu_ps(in+c+1)),twice);
        const auto yy=_mm_sub_ps(_mm_add_ps(_mm_loadu_ps(in+c-w),_mm_loadu_ps(in+c+w)),twice);
        const auto correction=_mm_mul_ps(_mm_set1_ps(.5f),_mm_add_ps(_mm_mul_ps(cu,xx),_mm_mul_ps(cv,yy)));
        const auto lo=_mm_min_ps(_mm_min_ps(a,b),_mm_min_ps(d,e));
        const auto hi=_mm_max_ps(_mm_max_ps(a,b),_mm_max_ps(d,e));
        _mm_storeu_ps(dest,_mm_max_ps(lo,_mm_min_ps(hi,_mm_sub_ps(value,correction))));
    };
    sample(field.current.data(),out);
    sample(field.next.data(),outNext);
    return true;
}
#endif
}

// Distance is a fraction of pane height, positive for rising lyrics. Integrate
// only the distance actually travelled, including during interrupted slides.
void MistField::LyricWind::push(float y,float span,float font,float distance) {
    if (distance==0 || span<=0) return;
    const bool reversing=!velocity.empty() && lastUp!=(distance>0);
    lastUp=distance>0;
    if (velocity.empty()) {
        velocity.assign(cols*rows,0.f);
        scratch.resize(velocity.size());
    }
    // Move a broad front along with its trailing edge so a cloud can travel
    // with the text without stretching into a thin column.
    const float rx=.5f*viewWidth*std::min(.72f,.26f+.78f*span);
    const float ry=.5f*viewHeight*std::min(.34f,.23f+2.f*font);
    const float cy=.5f*(margin+y*viewHeight),impulse=7.4f*viewHeight*distance;
    for (int j=std::max(0,int(cy-ry));j<rows && j<=cy+ry;++j) {
        const float v=(j-cy)/ry;
        for (int i=0;i<cols;++i) {
            const float u=(i-cols*.5f)/rx;
            const float w=1-u*u-v*v;
            if (w<=0) continue;
            auto& speed=velocity[j*cols+i];
            const float weight=w*w;
            // Soften the previous gust once at the turning point. Air
            // outside the moving row keeps travelling in its old direction.
            if (reversing) speed*=1-weight;
            speed=std::clamp(speed+impulse*weight,-maxSpeed,maxSpeed);
        }
    }
}

void MistField::LyricWind::advance(float seconds,MistField& clouds) {
    // Advect signed velocity in one grid. Rising air arrives from below,
    // falling air from above. Opposing currents cancel where they meet.
    constexpr float diffusion=2.25f,travel=33.f,decay=1.25f,frequency=60.f;
    static_assert(4*diffusion+travel+decay<=frequency);
    const int steps=std::max(1,int(std::ceil(seconds*frequency)));
    const float dt=seconds/steps,spread=dt*diffusion,carry=dt*travel;
    const float keep=1-4*spread-carry-dt*decay;
    for (int substep=0;substep<steps;++substep) {
        float peak=0;
        for (int y=0;y<rows;++y) {
            const int k=y*cols;
            for (int x=0;x<cols;++x) {
                const int i=k+x;
                const float above=y?velocity[i-cols]:0;
                const float below=y+1<rows?velocity[i+cols]:0;
                const float incoming=std::max(0.f,below)+std::min(0.f,above);
                const float neighbors=(x?velocity[i-1]:velocity[i])+(x+1<cols?velocity[i+1]:velocity[i])+
                                      above+below;
                scratch[i]=keep*velocity[i]+spread*neighbors+carry*incoming;
                peak=std::max(peak,std::abs(scratch[i]));
            }
        }
        velocity.swap(scratch);
        if (peak<.08f) {
            clear();
            return;
        }
        transport(dt,clouds);
    }
}

void MistField::LyricWind::transport(float dt,MistField& clouds) {
    // Use the idle solver buffer for a stream function. Its curl draws air
    // behind the moving core and fans it out ahead, replenishing the gap.
    // No damping at the visible edges: the flow extends past all four.
    for (int y=0;y<rows;++y) for (int x=0;x<cols;++x) {
        const int k=y*cols+x;
        scratch[k]=(x-cols*.5f)*velocity[k]*dt;
    }

    // Copy still air in bulk. Interpolating two quiet rows cannot produce
    // a displacement larger than either row's maximum.
    shifted=clouds.current;
    shiftedNext=clouds.next;
    auto middle=[](Point a,Point b) { return Point{(a.x+b.x)*.5f,(a.y+b.y)*.5f}; };
    std::array<Point,cols> upper{},lower{};
    std::array<float,width> dxRow{},dyRow{};
    bool active=false;
    for (int j=1;j<=rows;++j) {
        float peak=0;
        if (j>=rows-1) lower={};
        else for (int x=1;x<cols-1;++x) {
            const int k=j*cols+x;
            const float dx=(scratch[k+cols]-scratch[k-cols])*.5f;
            const float dy=(scratch[k-1]-scratch[k+1])*.5f;
            // Retain some direct lift so the two side currents are softer
            // than the motion over the highlighted line.
            constexpr float circulation=.7f;
            const float lift=dt*velocity[k];
            lower[x]={circulation*dx,circulation*dy-(1-circulation)*lift};
            peak=std::max(peak,std::abs(lower[x].x)+std::abs(lower[x].y));
        }
        const bool nextActive=peak>=minMotion;
        if (active || nextActive) for (int row=active?0:1;row<2;++row) {
            const int y=2*(j-1)+row;
            Point left{};
            for (int x=1;x<cols;++x) {
                const Point right=row?middle(upper[x],lower[x]):upper[x];
                const Point mid=middle(left,right);
                dxRow[2*x-1]=mid.x;
                dyRow[2*x-1]=mid.y;
                dxRow[2*x]=right.x;
                dyRow[2*x]=right.y;
                left=right;
            }
            static_assert(width%4==0);
            for (int x=0;x<width;x+=4) {
                const int k=y*width+x;
#if defined(_M_X64)
                if (driftFour(clouds,x,y,_mm_loadu_ps(dxRow.data()+x),_mm_loadu_ps(dyRow.data()+x),
                              shifted.data()+k,shiftedNext.data()+k)) continue;
#endif
                for (int n=0;n<4;++n) {
                    const float dx=dxRow[x+n],dy=dyRow[x+n];
                    if (std::abs(dx)+std::abs(dy)<minMotion) continue;
                    driftCell(clouds.current.data(),clouds.next.data(),shifted[k+n],shiftedNext[k+n],x+n-dx,y-dy);
                }
            }
        }
        active=nextActive;
        upper=lower;
    }
    clouds.current.swap(shifted);
    clouds.next.swap(shiftedNext);
}

void MistField::advance(float seconds,float speed) {
    if (seconds<=0 || speed<=0) return;
    if (current.empty()) {
        current=mistSource();
        next.resize(current.size());
        transportMist(*this,next);
    }
    blend+=seconds*speed/step;
    while (blend>=1) {
        blend-=1;
        current.swap(next);
        ++frame;
        transportMist(*this,next);
    }
    // Follow the lyric's wall-clock motion even at low ambient wind speeds.
    if (!lyricWind.velocity.empty()) lyricWind.advance(seconds,*this);
    ++revision;
}

void MistField::tint(const std::vector<Color>& tints,std::vector<Color>& pixels) const {
    pixels.resize(mistWidth*mistHeight);
    const auto* a=current.empty()?mistSource().data():current.data();
    const auto* b=next.empty()?a:next.data();
    for (int y=0;y<mistHeight;++y) {
        auto* out=pixels.data()+y*mistWidth;
        const auto* ramp=tints.data()+y*256;
        for (int x=0;x<mistWidth;++x) {
            const int k=(y+MistField::margin)*MistField::width+x+MistField::margin;
            const float cloud=a[k]+blend*(b[k]-a[k]);
            out[x]=ramp[int(cloud*255+.5f)];
        }
    }
}
