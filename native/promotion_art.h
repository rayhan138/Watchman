#pragma once

#include "license_offer.h"
#include <d2d1.h>
#include <cmath>

namespace WatchmanLicense {
// Small native illustrations. The server can select a preset, never supply
// markup, executable content, assets or arbitrary drawing commands.
template<class Painter>
void DrawMotif(Painter& ui, D2D1_RECT_F rect, Motion motion, float progress,
               D2D1_COLOR_F backdrop, D2D1_COLOR_F accent) {
    using namespace D2D1;
    const float scale = (std::min)(1.f,(rect.right-rect.left)/96.f);
    const float x = (rect.right+rect.left)/2, y = (rect.bottom+rect.top)/2;
    const float t = motion == Motion::None ? 1.f : progress;
    const D2D1_COLOR_F gold = ColorF(ui.dark ? 0xFFD574 : 0xAA5900);
    const D2D1_COLOR_F ribbon = ColorF(ui.dark ? 0xFFA4C0 : 0xBE305C);
    const auto dot = [&](float a,float b,float r,D2D1_COLOR_F color) {
        ui.target->FillEllipse(Ellipse(Point2F(x+a*scale,y+b*scale),r*scale,r*scale),ui.Color(color));
    };
    const auto line = [&](float a,float b,float c,float d,D2D1_COLOR_F color,float weight=1.6f) {
        ui.Line(x+a*scale,y+b*scale,x+c*scale,y+d*scale,color,weight*scale);
    };
    const auto star = [&](float a,float b,float r,D2D1_COLOR_F color) {
        line(a-r,b,a+r,b,color);
        line(a,b-r*1.3f,a,b+r*1.3f,color);
    };
    if (motion == Motion::Confetti) {
        const float lift = (1-t)*7 - 4*std::sin(6.283185f*t)*(1-t);
        const auto box = [&](float half,float top,float bottom) {
            auto r=RectF(x-half*scale,y+(top+lift)*scale,x+half*scale,y+(bottom+lift)*scale);
            ui.Fill(r,backdrop,3*scale);
            ui.Fill(RectF(x-4*scale,r.top,x+4*scale,r.bottom),ribbon,0);
            ui.Stroke(r,ui.ink,3*scale,1.7f*scale);
        };
        for (float side : {-1.f,1.f}) {
            const auto loop=Ellipse(Point2F(x+side*7*scale,y+(lift-13)*scale),7*scale,5.5f*scale);
            ui.target->DrawEllipse(loop,ui.Color(ribbon),2.5f*scale);
        }
        box(19,0,22);
        box(22,-8,1);
        for (int i=0; i<12; ++i) {
            const float theta=i*.523599f+.23f;
            const float radius=16+21*t+3*std::sin(t*5+i);
            const float a=radius*std::cos(theta), b=.83f*radius*std::sin(theta);
            if (std::abs(a)<24 && std::abs(b)<23) continue;
            if (i%3 == 0) star(a,b,3.f,gold);
            else line(a-1.5f,b-2*std::cos(theta+t*6),a+1.5f,b+2*std::cos(theta+t*6),i%2?accent:ribbon,2.5f);
        }
    } else if (motion == Motion::Snow) {
        for (int i=0;i<19;++i)
            dot(float((i*29)%80)-40 + 3*std::sin(i+t*4),float((i*23)%52)-39+t*19,1.f+(i%3)*.5f,accent);
        for (float a : {-19.f,0.f,19.f}) {
            const float base=a==0?26.f:21.f, top=a==0?-20.f:-5.f;
            line(a,top,a,base,ui.ink,2);
            for (int i=0;i<3;++i) {
                const float b=top+i*(base-top)*.23f;
                for (float side : {-1.f,1.f})
                    line(a,b,a+side*(7+i*3),b+10+i*2,accent,3);
            }
        }
        star(0,-27,4,gold);
    } else if (motion == Motion::Crescent) {
        const float b=6.f*(1-t);
        dot(-6,b,22,gold);
        dot(2,b-7,20,backdrop);
        star(12,b-8,4.f+1.5f*std::sin(6.28f*t),gold);
        star(27,9-b,3,accent);
        star(-25,-23+b,3,accent);
        dot(28,-20,1.7f,ui.ink);
        dot(12,25,1.6f,gold);
    } else if (motion == Motion::Lights) {
        line(-12,25,12,25,ui.ink,2.5f);
        line(0,-12,0,25,ui.ink,2.5f);
        for (int i=-4; i<=4; ++i) {
            const float a=i*8.f, b=i==0?-19.f:-8.f;
            line(a,b,a,3,accent,3.5f);
            line(a,3,0,7+std::abs(i)*2.f,ui.ink,1.4f);
            auto glow=gold;
            glow.a=.08f+.18f*t;
            const float flame=b-6+std::sin(8*t+i)*(1-t)*3;
            dot(a,flame,6,glow);
            dot(a,flame,2.3f,gold);
        }
    }
}
} // namespace WatchmanLicense
