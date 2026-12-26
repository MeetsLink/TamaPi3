#include "switcher_draw.h"
#include "ble_management.h"
#include "switcher_motion.h"
#include "figure_picker.h"
#include "quick_panel.h"
#include "menu_font.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <cstdio>

#ifdef ESP_PLATFORM
#define MENU_EMBEDDED_FONT
#else
#define MENU_EMBEDDED_FONT __attribute__((weak))
#endif
extern "C" {
extern const uint8_t _binary_menu_han_bin_start[] MENU_EMBEDDED_FONT;
extern const uint8_t _binary_menu_han_bin_end[] MENU_EMBEDDED_FONT;
extern const uint8_t _binary_title_font_bin_start[] MENU_EMBEDDED_FONT;
extern const uint8_t _binary_title_font_bin_end[] MENU_EMBEDDED_FONT;
extern const uint16_t _binary_gift_bin_start[] MENU_EMBEDDED_FONT;
}

namespace {
constexpr int W = 240;
constexpr uint16_t wire(uint16_t c) { return (c >> 8) | (c << 8); }
constexpr uint16_t rgb(unsigned hex) {
    return ((hex>>8)&0xf800) | ((hex>>5)&0x07e0) | ((hex>>3)&31);
}
constexpr uint16_t edge=rgb(0xb56a89), sideEdge=rgb(0xb299ae), matte=rgb(0xfffbf5),
    primary=rgb(0x4b2942), secondary=rgb(0x66495e), accent=rgb(0xb54974);
constexpr MenuTint cream{255,244,240}, emptyTint{230,212,224};
constexpr int Samples=60;
MenuTint wide[8][Samples];
alignas(4) uint16_t paper[2][W];
int paperBand;
uint8_t bow[16][32];
uint16_t cached[2][W];
uint16_t transitionRow[128];
uint8_t cornerAlpha[5][5];
int rowId[2];
struct Axis { uint8_t src, weight; };
Axis axis[W];
int scale;
int giftSlide;
MenuTint mix(MenuTint a, MenuTint b, int w) {
    auto lerp=[w](int x,int y){ return uint8_t((x*(256-w)+y*w+128)>>8); };
    return {lerp(a.r,b.r),lerp(a.g,b.g),lerp(a.b,b.b)};
}
void backdrop(const MenuFrame &f) {
    // Use the same continuous position as the screens, including mid-gesture reversals.
    const MenuBackdrop *left=nullptr, *right=nullptr;
    int leftWeight=0, rightWeight=0;
    for (int i=0;i<f.count;++i) {
        const auto &c=f.cards[i];
        int weight=std::max(0,160-std::abs(c.center-W/2));
        if (c.center<=W/2 && weight>leftWeight) { left=c.backdrop; leftWeight=weight; }
        if (c.center>W/2 && weight>rightWeight) { right=c.backdrop; rightWeight=weight; }
    }
    int sum=leftWeight+rightWeight, w=sum ? (rightWeight*256+sum/2)/sum : 0;
    for (int y=0;y<8;++y) {
        MenuTint row[8];
        // Leave more of the screenshot at the top, and lift the paper behind the type.
        int veil=76+std::max(0,y-3)*26;
        for (int x=0;x<8;++x)
            row[x]=mix(mix(left ? left->cells[y][x] : emptyTint,
                           right ? right->cells[y][x] : emptyTint,w),cream,veil);
        for (int x=0;x<Samples;++x) {
            int u=x*(7*256)/(Samples-1), cell=u>>8;
            wide[y][x]=mix(row[cell],row[std::min(7,cell+1)],u&255);
        }
    }
    paperBand=-1;
}
uint16_t quantize(MenuTint c,int d) {
    // Ordered dithering keeps large gradients smooth at native RGB565 depth.
    unsigned r=std::min(31,(c.r+d)>>3), g=std::min(63,(c.g+(d>>1))>>2), b=std::min(31,(c.b+d)>>3);
    return wire((r<<11)|(g<<5)|b);
}
void paintBackdrop(uint16_t *line,int y) {
    int band=y/4;
    if (paperBand!=band) {
        paperBand=band;
        int v=band*(7*256)/(Samples-1), cell=v>>8;
        auto *a=wide[cell], *b=wide[std::min(7,cell+1)];
        for (int x=0;x<Samples;++x) {
            MenuTint c=mix(a[x],b[x],v&255);
            auto *p=paper[0]+x*4, *q=paper[1]+x*4;
            p[0]=p[2]=quantize(c,0); p[1]=p[3]=quantize(c,4);
            q[0]=q[2]=quantize(c,6); q[1]=q[3]=quantize(c,2);
        }
    }
    memcpy(line,paper[y&1],sizeof paper[0]);
}
void span(uint16_t *line, int a, int b, uint16_t color) {
    a = std::max(0, a); b = std::min(W, b);
    if (a < b) std::fill(line + a, line + b, color);
}
uint16_t blend(uint16_t a, uint16_t b, unsigned w) {
    constexpr uint32_t mask = 0x07e0f81f;
    uint32_t p = (a | (uint32_t(a) << 16)) & mask, q = (b | (uint32_t(b) << 16)) & mask;
    p = (p + (((q - p) * w) >> 5)) & mask;
    return uint16_t(p | (p >> 16));
}
const uint16_t *sourceRow(const MenuCard &card,int sy) {
    const uint16_t *src=card.pixels+sy*128;
    if (!card.muted || card.originalWeight==32) return src;
    const uint16_t *from=card.muted+sy*128;
    if (!card.originalWeight) return from;
    for (int x=0;x<128;++x) transitionRow[x]=blend(from[x],src[x],card.originalWeight);
    return transitionRow;
}
const uint16_t *horizontal(const MenuCard &card, int sy) {
    int slot = sy & 1;
    if (rowId[slot] != sy) {
        rowId[slot] = sy;
        const uint16_t *src=sourceRow(card,sy);
        for (int x = 0; x < scale; ++x) {
            Axis a = axis[x];
            cached[slot][x] = a.weight ? blend(src[a.src], src[a.src+1], a.weight) : src[a.src];
        }
    }
    return cached[slot];
}
void inkPixel(uint16_t *line, int x, uint16_t color, unsigned alpha) {
    if (x>=0 && x<W) line[x]=wire(blend(wire(line[x]),color,alpha));
}
void boxRow(uint16_t *line,int y,int left,int top,int size,uint16_t color) {
    int row=y-top;
    if (row<0 || row>=size) return;
    int d=std::min(row,size-1-row);
    if (d>=5) { span(line,left,left+size,wire(color)); return; }
    span(line,left+5,left+size-5,wire(color));
    for (int x=0;x<5;++x) {
        inkPixel(line,left+x,color,cornerAlpha[d][x]);
        inkPixel(line,left+size-1-x,color,cornerAlpha[d][x]);
    }
}
// Each frame has a card width and two layers of 2x pixel art sharing a
// scanline index. Draw into the DMA stripe without a second frame buffer.
constexpr unsigned rearPaper=16;
const uint8_t *giftSizes() {
    return reinterpret_cast<const uint8_t *>(_binary_gift_bin_start+4*16);
}
void paintGift(const MenuCard &c,int y,uint16_t *line,unsigned layer=0) {
    if (c.giftFrame<0 || c.giftFrame>=SwitcherMotion::GiftFrames || y>=240) return;
#ifndef ESP_PLATFORM
    if (!_binary_gift_bin_start) return;
#endif
    auto *palette=_binary_gift_bin_start+16*(c.giftTheme%4);
    auto *rows=reinterpret_cast<const uint32_t *>(giftSizes()+SwitcherMotion::GiftFrames);
    auto *data=reinterpret_cast<const uint8_t *>(_binary_gift_bin_start);
    int row=c.giftFrame*120+y/2;
    int x=c.center-120;
    for (auto p=data+rows[row],end=data+rows[row+1]; p<end && x<W; p+=2) {
        int right=x+2*p[0];
        if (p[1] && (p[1]&rearPaper)==layer && right>0) span(line,x,right,wire(palette[p[1]&15]));
        x=right;
    }
}
void paintCard(const MenuCard &c, int y, uint16_t *line) {
    int left=c.center-c.size/2, iy=y-c.top;
    boxRow(line,y,left-4,c.top-3,c.size+8,rgb(0xcba9b7));
    boxRow(line,y,left-4,c.top-4,c.size+8,c.selected ? edge : sideEdge);
    boxRow(line,y,left-3,c.top-3,c.size+6,matte);
    if (iy < 0 || iy >= c.size) return;
    int a = std::max(0,-left), b = std::min(c.size,W-left);
    if (a >= b) return;
    if (c.pixels && c.size != 128) {
        Axis v = axis[iy];
        auto first = horizontal(c,v.src);
        auto second = v.weight ? horizontal(c,v.src+1) : first;
        for (int x=a; x<b; ++x) line[left+x] = wire(v.weight ? blend(first[x],second[x],v.weight) : first[x]);
    } else if (c.pixels) {
        const uint16_t *row=sourceRow(c,iy);
        for (int x=a; x<b; ++x) line[left+x] = wire(row[x]);
    } else {
        span(line,left+a,left+b,wire(rgb(0xe8dce5)));
        // A dormant LCD for a machine that has no readable saved frame.
        if (std::abs(iy-c.size/2) < 2)
            for (int k=-1;k<=1;++k) span(line,c.center+7*k-1,c.center+7*k+2,wire(secondary));
    }
}
unsigned codepoint(const char *&p) {
    unsigned lead=static_cast<unsigned char>(*p++);
    if (lead<128) return lead;
    int extra=lead>=0xf0 && lead<=0xf4 ? 3 : lead>=0xe0 && lead<0xf0 ? 2 : lead>=0xc2 && lead<0xe0 ? 1 : 0;
    if (!extra) return '?';
    unsigned cp=lead&((1u<<(6-extra))-1);
    for (int i=0;i<extra;++i) {
        unsigned next=static_cast<unsigned char>(*p);
        if ((next&0xc0)!=0x80) return '?';
        cp=(cp<<6)|(next&63); ++p;
    }
    return cp;
}
const uint8_t *wideGlyph(unsigned cp,const uint8_t *base,const uint8_t *end) {
    if (!base || cp<0x3000 || cp>0x9fff) return nullptr;
    // Little-endian code point followed by sixteen 16-bit bitmap rows.
    constexpr int recordSize=34;
    int lo=0, hi=(end-base)/recordSize;
    while (lo<hi) {
        int mid=(lo+hi)/2;
        const uint8_t *record=base+mid*recordSize;
        unsigned key=record[0]+256u*record[1];
        if (key==cp) return record+2;
        if (key<cp) lo=mid+1; else hi=mid;
    }
    return nullptr;
}
struct PlacedGlyph { const uint8_t *data; int x, width; };
template<int N> struct Label { PlacedGlyph letters[N]; int count, left, width; };
Label<76> nameLabel, detailLabel;
Label<5> knobName[2], knobValue[2], sleepLabel;
Label<5> batteryLabel, timeLabel;
Label<4> lcdLabel, styleLabels[TP_LCD_STYLES], pageLabels[2], doneLabel;
Label<8> receiveTitle;
Label<16> receiveDetail;
Label<8> figureTitle, figureAction, figureNumber[3];
Label<24> figureName;
enum class Face { Standard, ModelTitle };
template<int N> void layout(Label<N> &label,const char *text,Face face=Face::Standard) {
    // The title font starts with 95 native 8x16 ASCII cells followed by wide records.
    const uint8_t *titleFont=face==Face::ModelTitle ? _binary_title_font_bin_start : nullptr;
    int width=0; label.count=0;
    while (text && *text && label.count<N) {
        unsigned cp=codepoint(text);
        const uint8_t *bitmap=nullptr;
        if (cp>=127 && titleFont)
            bitmap=wideGlyph(cp,titleFont+95*16,_binary_title_font_bin_end);
        if (cp>=127 && !bitmap) {
            auto end=MenuCodepoints+sizeof MenuCodepoints/sizeof MenuCodepoints[0];
            auto it=std::lower_bound(MenuCodepoints,end,cp);
            bitmap=it!=end && *it==cp ? MenuWide[it-MenuCodepoints] :
                wideGlyph(cp,_binary_menu_han_bin_start,_binary_menu_han_bin_end);
        }
        int advance=bitmap ? 16 : 8;
        if (!bitmap) {
            unsigned index=(cp>=32 && cp<127 ? cp : '?')-32;
            bitmap=titleFont ? titleFont+index*16 : MenuAscii[index];
        }
        if (width+advance>228) break;
        label.letters[label.count++]={bitmap,width,advance};
        width+=advance;
    }
    label.width=width; label.left=(W-width)/2;
}
template<int N> void paintLabel(uint16_t *line,int y,int baseline,const Label<N> &label,uint16_t color) {
    int row=y-baseline+14;
    if (row<0 || row>=16) return;
    for (int n=0;n<label.count;++n) {
        const auto &g=label.letters[n];
        const auto *bits=g.data+row*(g.width/8);
        for (int x=0;x<g.width;++x) {
            int px=label.left+g.x+x;
            if (unsigned(px)<W && (bits[x/8] & (0x80u>>(x&7)))) line[px]=wire(color);
        }
    }
}

// Horizontal capsule with subpixel coverage along its two circular ends.
void pill(uint16_t *line,int y,int x0,int x1,int center,int radius,uint16_t color) {
    int dy=std::abs(y-center);
    if (dy>radius) return;
    span(line,x0,x1+1,wire(color));
    for (int dx=1;dx<=radius;++dx) {
        int coverage=std::clamp(16+(radius*radius-dx*dx-dy*dy)*16/radius,0,32);
        if (!coverage) break;
        inkPixel(line,x0-dx,color,coverage);
        inkPixel(line,x1+dx,color,coverage);
    }
}
}

// Translate the converter's default titles only. Do not strip user-supplied
// names or change the version metadata used by the manager and save files.
const char *menuGameTitle(const char *name) {
    if (!name) return "";
    static constexpr struct { const char *original, *display; } titles[] = {
        {"iD L Princess Spacy v055", "iD L 公主版"},
        {"iD L v050 2011-02-24", "iD L 日版"},
        {"iD L v050 2011-01-14", "iD L 日版"},
        {"iD L English v053", "iD L 英文版"},
        {"iD L 15th Anniversary v054", "iD L 15 周年版"},
        {"Tamagotchi 4U v001", "4U"},
        {"Tamagotchi 4U+ v004", "4U+"},
        {"Plus Color v040 ZH r6", "Plus Color 中文版"},
    };
    for (const auto &entry : titles)
        if (!strcmp(name,entry.original)) return entry.display;
    return name;
}
void menuMutePreview(uint16_t pixels[128 * 128]) {
    for (int i=0; i<128*128; ++i) {
        unsigned c=pixels[i], r=c>>11, g=(c>>5)&63, b=c&31;
        r=(r<<3)|(r>>2); g=(g<<2)|(g>>4); b=(b<<3)|(b>>2);
        unsigned luminance=(77*r+150*g+29*b+128)>>8;
        // Keep the hue and luminance, with 30% of the original chroma.
        auto muted=[luminance](unsigned channel){ return (3*channel+7*luminance+5)/10; };
        pixels[i]=((muted(r)>>3)<<11)|((muted(g)>>2)<<5)|(muted(b)>>3);
    }
}
void menuFadeBackdrop(MenuBackdrop &out,const MenuBackdrop &from,const MenuBackdrop &to,unsigned originalWeight) {
    for (int y=0;y<8;++y) for (int x=0;x<8;++x)
        out.cells[y][x]=mix(from.cells[y][x],to.cells[y][x],int(originalWeight)*8);
}
void menuBlurPreview(MenuBackdrop &out,const uint16_t *pixels) {
    // Integrate every source texel. Two separable binomial passes spread each
    // 16-pixel cell across its neighbors before the small field is enlarged.
    MenuTint raw[8][8], horizontal[8][8];
    for (int y=0;y<8;++y) for (int x=0;x<8;++x) {
        unsigned r=0,g=0,b=0;
        for (int j=0;j<16;++j) for (int i=0;i<16;++i) {
            int at=(16*y+j)*128+16*x+i;
            unsigned c=pixels[at], red=c>>11, green=(c>>5)&63, blue=c&31;
            r+=(red<<3)|(red>>2); g+=(green<<2)|(green>>4); b+=(blue<<3)|(blue>>2);
        }
        raw[y][x]={uint8_t((r+128)>>8),uint8_t((g+128)>>8),uint8_t((b+128)>>8)};
    }
    auto blur=[](MenuTint a,MenuTint b,MenuTint c) { return mix(mix(a,c,128),b,128); };
    for (int y=0;y<8;++y) for (int x=0;x<8;++x)
        horizontal[y][x]=blur(raw[y][std::max(0,x-1)],raw[y][x],raw[y][std::min(7,x+1)]);
    for (int y=0;y<8;++y) for (int x=0;x<8;++x)
        out.cells[y][x]=blur(horizontal[std::max(0,y-1)][x],horizontal[y][x],horizontal[std::min(7,y+1)][x]);
}
static void initDecoration() {
    static bool initialized = false;
    if (!initialized) {
        for (int y=0;y<16;++y) for (int x=0;x<32;++x) {
            int hits=0;
            for (int j=0;j<4;++j) for (int i=0;i<4;++i) {
                float u=std::abs(x+(i+.5f)/4-16.f), v=y+(j+.5f)/4-7.f;
                float t=(u-7.4f)/6.2f, h=2.6f+.20f*u;
                bool wing=t*t+(v+.12f*u)*(v+.12f*u)/(h*h)<1;
                bool knot=u*u/6.f+v*v/7.f<1;
                bool tail=v>1 && v<7 && std::abs(u-.68f*v-1)<1.4f;
                hits+=wing || knot || tail;
            }
            bow[y][x]=hits*2;
        }
        for (int y=0;y<5;++y) for (int x=0;x<5;++x) {
            int inside=0;
            for (int j=0;j<8;++j) for (int i=0;i<8;++i) {
                int dx=79-16*x-2*i, dy=79-16*y-2*j;
                inside += dx*dx+dy*dy<=80*80;
            }
            cornerAlpha[y][x]=(inside+1)/2;
        }
        initialized=true;
    }
}
void menuEmptyBackdrop(MenuBackdrop &out) {
    for (auto &row:out.cells) for (auto &cell:row) cell=emptyTint;
}
void menuDrawBegin(const MenuFrame &f) {
    initDecoration();
    // Make room for the flying ribbons before they reach the adjacent cards.
    giftSlide=0;
    if (f.unwrapping) for (int i=0;i<f.count;++i) if (f.cards[i].selected) {
        int n=f.cards[i].giftFrame;
        float t=n<0 ? 1.f : std::min(1.f,n/15.f);
        giftSlide=int(std::lround(64*t*t*(3-2*t)));
    }
    const char *title=menuGameTitle(f.name);
    const char *detail=f.settings ? "WiFi  /  时钟" : f.unwrapping ? "" :
        f.unopened ? "点击拆开" : *title ? (f.current ? "当前" : "待机") : "";
    layout(nameLabel,title,f.settings ? Face::Standard : Face::ModelTitle);
    layout(detailLabel,f.status && *f.status ? f.status : detail);
    backdrop(f);
    scale = 128;
    for (int i=0;i<f.count;++i) {
        const auto &c=f.cards[i];
        if (c.pixels && c.size!=128) scale=c.size;
        if (c.giftFrame>SwitcherMotion::RibbonFrames && c.giftFrame<SwitcherMotion::GiftFrames) {
#ifndef ESP_PLATFORM
            if (!_binary_gift_bin_start) continue;
#endif
            scale=giftSizes()[c.giftFrame];
        }
    }
    for (int i=0;i<scale;++i) {
        int pos=(2*i+1)*128-scale/2;
        int texel=pos/scale, src=texel/2;
        axis[i] = {uint8_t(src),uint8_t(src<127 && (texel&1) ? (pos%scale)*32/scale : 0)};
    }
    rowId[0]=rowId[1]=-1;
}
void receiveDrawBegin(int percent,bool saves) {
    layout(receiveTitle,saves ? "游戏存档" : "正在接收游戏");
    char detail[32]{};
    if (percent>=0) snprintf(detail,sizeof detail,"当前文件  %d%%",percent);
    layout(receiveDetail,detail);
}

void receiveDrawRows(void *context,unsigned top,unsigned rows,uint16_t *out) {
    const int percent=*static_cast<const int*>(context);
    constexpr auto paper=rgb(0xfff6f1), blush=rgb(0xf6dfe6), track=rgb(0xecdadd);
    for (int y=int(top);y<int(top+rows);++y,out+=W) {
        std::fill_n(out,W,wire(paper));
        pill(out,y,120,120,93,31,blush);
        // Rounded strokes form a download arrow above the receiving tray.
        if (y>=77 && y<=99) pill(out,y,120,120,y,2,accent);
        if (y>=90 && y<=99) {
            int dx=99-y;
            pill(out,y,120-dx,120-dx,y,2,accent);
            pill(out,y,120+dx,120+dx,y,2,accent);
        }
        pill(out,y,109,131,107,2,accent);
        paintLabel(out,y,148,receiveTitle,primary);
        if (percent>=0) {
            pill(out,y,68,172,169,2,track);
            if (percent) pill(out,y,68,68+(104*percent+50)/100,169,2,accent);
            paintLabel(out,y,193,receiveDetail,secondary);
        }
    }
}

void quickDrawBegin(const QuickFrame &f) {
    char clockText[8]="--:--";
    if (f.status.minutes>=0) {
        unsigned m=unsigned(f.status.minutes)%1440;
        snprintf(clockText,sizeof clockText,"%02u:%02u",m/60,m%60);
    }
    layout(timeLabel,clockText);
    timeLabel.left=17;
    static int previous[2]={-1,-1};
    if (previous[0]<0) {
        layout(sleepLabel,"熄屏");
        layout(lcdLabel,"液晶效果");
        lcdLabel.left=(QuickPanel::LcdLeft+QuickPanel::LcdRight-lcdLabel.width)/2;
        constexpr int width=QuickPanel::StyleWidth, count=QuickPanel::PerPage;
        const char *names[]={"原色","GB","投影","琥珀","G&W","蓝灰","反显","灰绿"};
        static_assert(sizeof names/sizeof *names==TP_LCD_STYLES);
        for (int i=0;i<TP_LCD_STYLES;++i) {
            layout(styleLabels[i],names[i]);
            styleLabels[i].left=(i%count)*width+(width-styleLabels[i].width)/2;
        }
        for (int i=0;i<2;++i) {
            layout(pageLabels[i],i ? "2/2" : "1/2");
            pageLabels[i].left=count*width+(width-pageLabels[i].width)/2-3;
        }
        layout(doneLabel,"完成");
        doneLabel.left=W-width+(width-doneLabel.width)/2;
    }
    sleepLabel.left=((f.lcdStyle>=0 ? QuickPanel::SplitSleepLeft+QuickPanel::SplitSleepRight : W)-sleepLabel.width)/2;
    if (!f.picking) {
        char text[16];
        if (f.status.battery<0) layout(batteryLabel,"--");
        else {
            snprintf(text,sizeof text,"%d%%",f.status.battery);
            layout(batteryLabel,text);
        }
        batteryLabel.left=185-batteryLabel.width;
    }
    for (int i=0;i<2;++i) {
        int value=i ? f.light : f.volume;
        if (previous[i]==value) continue;
        if (previous[i]<0) {
            layout(knobName[i],i ? "亮度" : "音量");
            knobName[i].left=QuickPanel::Left;
        }
        char number[6];
        snprintf(number,sizeof number,"%d%%",value);
        layout(knobValue[i],number);
        knobValue[i].left=QuickPanel::Right-knobValue[i].width;
        previous[i]=value;
    }
}

static void drawStatus(uint16_t *out,int y,const QuickStatus &status) {
    constexpr auto base=rgb(0xffedf0), faint=rgb(0xdac4ce), green=rgb(0x27836a);
    std::fill_n(out,W,wire(y==QuickPanel::StatusHeight-1 ? rgb(0xf2dbe3) : base));
    int bars=status.signal();
    paintLabel(out,y,23,timeLabel,primary);
    constexpr int wifiX=77;
    // Four signal levels, with a diagonal cut through the disconnected icon.
    int dy=23-y;
    if (dy>=-1 && dy<=14) {
        for (int x=-11;x<=11;++x) {
            int d2=x*x+dy*dy;
            int level=d2<9 ? 1 : d2<49 ? 2 : d2<121 ? 3 : 4;
            int radius=4*level-3;
            int edge=std::min(d2-(radius-1)*(radius-1),(radius+1)*(radius+1)-d2);
            int alpha=std::clamp(16+edge*16/radius,0,32);
            if (level==1 && d2<4) alpha=32;
            if (level>1) alpha=std::min(alpha,std::clamp(20+(dy-std::abs(x))*22,0,32));
            if (alpha) inkPixel(out,wifiX+x,!bars ? secondary : level<=bars ? accent : faint,alpha);
        }
        if (!bars) {
            int x=wifiX+6-dy;
            span(out,x-2,x+3,wire(base));
            span(out,x-1,x+1,wire(secondary));
        }
    }
    if (status.linked && y>=9 && y<=25) {
        int d=std::abs(y-17);
        constexpr auto blue=rgb(0x3468ac);
        constexpr int center=103;
        span(out,center,center+2,wire(blue));
        if (d<=5) span(out,center-d,center-d+2,wire(blue));
        int x=center+std::min(d,8-d);
        span(out,x,x+2,wire(blue));
    }
    using Mode=BatteryMeter::Mode;
    const bool charging=status.power==Mode::Charging;
    uint16_t ink=charging || status.power==Mode::Full ? green :
                 status.battery>=0 && status.battery<=15 ? rgb(0xbd3440) : primary;
    paintLabel(out,y,23,batteryLabel,ink);
    const int d=std::abs(y-17);
    if (d<=6) {
        int inset=d==6 ? 2 : d==5 ? 1 : 0;
        span(out,192+inset,217-inset,wire(ink));
        if (d<=4) span(out,194,215,wire(base));
        if (d<=3) {
            span(out,218,220,wire(ink));
            if (status.battery>0) span(out,195,195+std::max(1,(19*status.battery+50)/100),wire(ink));
        }
    }
    const int x=batteryLabel.left-11;
    if (charging && d<=7) {
        if (y<=17) span(out,x-4+d*2/3,x+1+d/3,wire(ink));
        if (y>=17) span(out,x-1-d/3,x+4-d*2/3,wire(ink));
    } else if (status.power==Mode::Usb && d<=7) {
        constexpr auto plug=wire(rgb(0x3468ac));
        if (y<14) {
            span(out,x-4,x-2,plug);
            span(out,x+2,x+4,plug);
        } else {
            int half=y<=18 ? 6 : y==19 ? 5 : y==20 ? 4 : 1;
            span(out,x-half,x+half,plug);
        }
    } else if (status.power==Mode::Full && y>=12 && y<=22) {
        const int row=y-12;
        const int right=x+6-std::max(0,row-1);
        span(out,right-1,right+2,wire(green));
        if (row>=5) {
            const int left=x-6+std::min(4,row-5);
            span(out,left-1,left+2,wire(green));
        }
    }
}

void quickDrawRows(void *context,unsigned top,unsigned rows,uint16_t *out) {
    const auto &f=*static_cast<const QuickFrame*>(context);
    constexpr auto paperColor=rgb(0xfff6f1), track=rgb(0xecdadd), grip=rgb(0xc3a4ae);
    for (unsigned screen=top;screen<top+rows && int(screen)<f.height;++screen,out+=W) {
        if (f.picking) {
            constexpr uint16_t tint[]={rgb(0xe7e7e7),rgb(0xb0c66b),rgb(0xd2dcd2),rgb(0xffd27b),
                rgb(0xe4dcc6),rgb(0xc1ddee),rgb(0x102035),rgb(0xb2bea8)};
            constexpr uint16_t ink[]={rgb(0x181818),rgb(0x102f29),rgb(0x182a35),rgb(0x392121),
                rgb(0x211e1b),rgb(0x16284d),rgb(0xc0ffe4),rgb(0x202a23)};
            constexpr int width=QuickPanel::StyleWidth, cy=TP_GO_LCD_TOP/2;
            std::fill_n(out,W,wire(paperColor));
            for (int i=0;i<QuickPanel::PerPage;++i) {
                int k=f.lcdPage*QuickPanel::PerPage+i, mid=i*width+width/2;
                bool selected=k==f.lcdStyle;
                pill(out,screen,mid-6,mid+6,cy,13,tint[k]);
                if (selected) pill(out,screen,mid-9,mid+9,cy+17,1,accent);
                paintLabel(out,screen,cy+6,styleLabels[k],ink[k]);
            }
            paintLabel(out,screen,cy+6,pageLabels[f.lcdPage],secondary);
            int dy=std::abs(int(screen)-cy);
            if (dy<=4) pill(out,screen,W-width-4-dy,W-width-4-dy,screen,1,secondary);
            paintLabel(out,screen,cy+6,doneLabel,accent);
            continue;
        }
        int y=int(screen)+QuickPanel::Height-f.height;
        if (y<QuickPanel::StatusHeight) { drawStatus(out,y,f.status); continue; }
        std::fill_n(out,W,wire(paperColor));
        int i=y>=QuickPanel::LightTop, cy=i ? QuickPanel::LightY : QuickPanel::VolumeY;
        auto ink=i ? rgb(0x976990) : rgb(0xba5478);
        paintLabel(out,y,cy-22,knobName[i],primary);
        paintLabel(out,y,cy-22,knobValue[i],ink);
        int value=i ? f.light-QuickPanel::MinLight : f.volume;
        int range=i ? 100-QuickPanel::MinLight : 100;
        int thumb=QuickPanel::Left+(value*(QuickPanel::Right-QuickPanel::Left)+range/2)/range;
        pill(out,y,QuickPanel::Left,QuickPanel::Right,cy,4,track);
        pill(out,y,QuickPanel::Left,thumb,cy,4,ink);
        pill(out,y,thumb,thumb,cy,9,ink);
        pill(out,y,thumb,thumb,cy,6,rgb(0xfffdf9));
        if (f.lcdStyle>=0) {
            pill(out,y,QuickPanel::LcdLeft+16,QuickPanel::LcdRight-16,QuickPanel::SleepY,16,track);
            paintLabel(out,y,QuickPanel::SleepY+6,lcdLabel,primary);
            pill(out,y,QuickPanel::SplitSleepLeft+16,QuickPanel::SplitSleepRight-16,QuickPanel::SleepY,16,track);
        } else pill(out,y,QuickPanel::SleepLeft+16,QuickPanel::SleepRight-16,QuickPanel::SleepY,16,track);
        paintLabel(out,y,QuickPanel::SleepY+6,sleepLabel,primary);
        pill(out,y,105,135,QuickPanel::Height-12,2,grip);
    }
}

static uint16_t figureTint(unsigned id) {
    constexpr uint16_t colors[]={rgb(0xffe3b3),rgb(0xffd6df),rgb(0xcdead8),rgb(0xf4d7ee),
        rgb(0xded9ff),rgb(0xfdd2c5),rgb(0xd2e3fa),rgb(0xfde9b3),rgb(0xc6e9ec),
        rgb(0xffd4de),rgb(0xede4b9),rgb(0xe1d5f7)};
    return colors[(id+9)%12];
}

void figureDrawBegin(const FigureFrame &frame) {
    initDecoration();
    if (!figureTitle.count) layout(figureTitle,"公仔芯片");
    layout(figureName,frame.name);
    auto id=frame.cards[0].id;
    const char *action=frame.failed ? "读取失败 重试" : frame.pending==id ? "取消插入"
        : frame.inserted==id ? "拔下芯片" : frame.pending || frame.inserted ? "更换芯片" : "插入芯片";
    layout(figureAction,action);
    // Carry each card's tint into the same soft background as the game switcher.
    paperBand=-1;
    for (auto &line:wide) std::fill_n(line,Samples,cream);
    for (int i=0;i<frame.count;++i) {
        char number[8];
        snprintf(number,sizeof number,"#%02u",frame.cards[i].id%256);
        layout(figureNumber[i],number);
        unsigned c=figureTint(frame.cards[i].id);
        MenuTint tint{uint8_t((c>>11)*255/31),uint8_t(((c>>5)&63)*255/63),uint8_t((c&31)*255/31)};
        for (int x=0;x<Samples;++x) {
            int weight=std::max(0,FigurePicker::Pitch-std::abs(frame.cards[i].center-4*x));
            for (int y=0;y<8;++y) {
                int amount=weight*(6-std::abs(y-3))/8;
                wide[y][x]=mix(wide[y][x],tint,amount);
            }
        }
    }
}

void settingsDrawRows(void *context,unsigned top,unsigned rows,uint16_t *out) {
    using namespace systemSettings;
    const auto &frame=*static_cast<SettingsFrame*>(context);
    const auto &p=*frame.panel;
    const auto &s=*frame.state;
    constexpr auto bg=rgb(0xfff5ef), soft=rgb(0xf6dfe4), mint=rgb(0x287a66);
    const char *title=p.page==Panel::Bluetooth ? "蓝牙管理" :
        p.page==Panel::Mobile ? (s.phone==Phone::Join ? "1  扫码连接热点" :
        s.phone==Phone::Browse ? "2  扫码打开网页" : "通过手机设置") :
        p.page==Panel::Home ? "设置" : p.page==Panel::Wireless ? "WiFi" :
        p.page==Panel::Clock ? "时钟" : p.page==Panel::Edit ? "设置时间" : "连接网络";
    const char *wifi=s.wifi==Wifi::Off ? "已关闭" : s.wifi==Wifi::Scanning ? "正在搜索" :
        s.wifi==Wifi::Connecting ? "正在连接" : s.wifi==Wifi::Online ? "已连接" :
        s.wifi==Wifi::Failed ? "连接失败" : s.count ? "选择网络" : "未找到网络";
    char text[48], current[16]="--:--";
    if (p.second>=0) {
        unsigned t=unsigned(p.second)%86400;
        snprintf(current,sizeof current,"%02u:%02u:%02u",t/3600,t/60%60,t%60);
        if (p.page==Panel::Home) current[5]=0;
    }
    for (int y=int(top); y<int(top+rows); ++y,out+=W) {
        std::fill_n(out,W,wire(y<39 ? soft : bg));
        auto label=[&](const char *str,int center,int mid,uint16_t color=primary,int width=224) {
            if (y<mid-8 || y>=mid+8) return;
            Label<28> l{};
            layout(l,str);
            while (l.width>width && l.count) l.width=l.letters[--l.count].x;
            l.left=center-l.width/2;
            paintLabel(out,y,mid+6,l,color);
        };
        auto toggle=[&](int cx,int cy,bool on) {
            pill(out,y,cx-10,cx+10,cy,11,on ? mint : rgb(0xb99dac));
            int x=cx+(on ? 10 : -10);
            pill(out,y,x,x,cy,8,matte);
        };
        if (y<39) {
            int d=std::abs(y-19);
            if (d<=7) span(out,18+d,21+d,wire(accent));
            label(title,120,19);
            if (p.page==Panel::Wireless) toggle(203,19,s.wifi!=Wifi::Off);
            continue;
        }
        if (p.page==Panel::Home) {
            for (int i=0;i<4;++i) {
                int mid=66+i*48;
                pill(out,y,33,207,mid,20,soft);
                if (i>=2) label(i==2 ? "通过手机设置" : "蓝牙管理",116,mid,primary);
                else {
                    label(i ? "时钟" : "WiFi",51,mid,primary);
                    label(i ? current : wifi,146,mid,accent);
                }
                label(">",207,mid,secondary);
            }
        } else if (p.page==Panel::Bluetooth) {
            label("TamaPi3",120,65,secondary);
            if (s.bluetooth==TP_MGR_PAIR) {
                label("请核对网页数字",120,97);
                snprintf(text,sizeof text,"%03u  %03u",s.passkey/1000,s.passkey%1000);
                pill(out,y,70,170,137,20,soft);
                label(text,120,137,accent);
            } else {
                label(s.bluetooth==TP_MGR_ONLINE ? "蓝牙已连接" : "等待蓝牙连接",120,108,accent);
                label(s.bluetooth==TP_MGR_ONLINE ? "请在网页中操作" : "请在网页中选择设备",120,142);
            }
            pill(out,y,52,188,204,20,accent);
            label(s.bluetooth==TP_MGR_PAIR ? "数字一致才确认" : "退出蓝牙管理",120,204,matte);
        } else if (p.page==Panel::Mobile) {
            if (s.phone==Phone::Join || s.phone==Phone::Browse) {
                // Integer module size and a white quiet zone of at least four modules.
                int n=s.code.dots[0], scale=164/(n+8), side=n*scale;
                if (y>=42 && y<206 && n>=21 && n<=33) {
                    span(out,38,202,wire(0xffff));
                    int row=y-(124-side/2);
                    if (row>=0 && row<side) for (int i=0;i<n;++i) {
                        int x=120-side/2+i*scale;
                        if (s.code.dark(i,row/scale)) span(out,x,x+scale,0);
                    }
                }
                label(s.phone==Phone::Join ? s.hotspot : "保持热点连接",81,223);
                unsigned left=unsigned(s.secondsLeft)%3600;
                snprintf(text,sizeof text,"%02u:%02u",left/60,left%60);
                label(text,201,223,accent);
            } else {
                label(s.phone==Phone::Failed ? "热点启动失败" :
                      s.phone==Phone::Expired ? "设置超时" :
                      s.phone==Phone::Done ? "设置完成" : "正在开启热点",120,102);
                if (s.phone!=Phone::Off) {
                    label(s.phone==Phone::Done && s.error ? "请检查网络设置" : "热点已关闭",120,135,secondary);
                    pill(out,y,69,171,196,21,accent);
                    label(s.phone==Phone::Done ? "返回" : "重新开始",120,196,matte);
                }
            }
        } else if (p.page==Panel::Clock) {
            pill(out,y,35,205,69,21,soft);
            label(current,82,69,primary); label("修改",185,69,accent);
            int z=std::abs(s.zone);
            snprintf(text,sizeof text,"UTC%c%02d:%02d",s.zone<0 ? '-' : '+',z/60,z%60);
            label(text,120,117); label("-",31,117,accent); label("+",209,117,accent);
            label("联网校时",57,161);
            label(s.wifi!=Wifi::Online ? "请连接WiFi" : s.timeReceived ? "已校准" : "正在校时",
                  174,161,s.timeReceived ? mint : secondary);
            label("彩屏游戏同步",68,202);
            label(s.error ? "保存失败" : "仅同步时分秒",68,222,secondary);
            toggle(197,211,s.syncGame);
        } else if (p.page==Panel::Edit) {
            for (int x : {65,175}) {
                pill(out,y,x-21,x+21,66,17,soft);
                pill(out,y,x-21,x+21,153,17,soft);
                label("+",x,66,accent); label("-",x,153,accent);
            }
            snprintf(text,sizeof text,"%02d 时",p.hour); label(text,65,110);
            snprintf(text,sizeof text,"%02d 分",p.minute); label(text,175,110);
            pill(out,y,47,193,206,19,accent);
            label("确定并将秒归零",120,206,matte);
        } else if (p.page==Panel::Wireless) {
            label(s.error ? "启动失败" : wifi,120,56,accent);
            if (s.wifi==Wifi::Off) {
                label("点击右上角打开",120,112);
                label("仅支持 2.4 GHz",120,143,secondary);
            } else if (s.wifi==Wifi::Online || s.wifi==Wifi::Connecting) {
                label(s.ssid,120,112);
                label("本次开机有效",120,146,secondary);
                pill(out,y,78,162,220,16,soft);
                label("断开",120,220,accent);
            } else if (s.wifi!=Wifi::Scanning) {
                for (int i=0;i<4 && p.first+i<s.count;++i) {
                    const auto &ap=s.list[p.first+i];
                    int mid=89+32*i;
                    pill(out,y,25,215,mid,14,soft);
                    label(ap.name,94,mid,primary,156);
                    label(!ap.supported ? "--" : ap.secure ? "加密" : "开放",201,mid,secondary);
                }
                if (p.first) label("上页",39,220);
                if (p.first+4<s.count) label("下页",201,220);
                label("刷新",120,220,accent);
            }
        } else if (p.page==Panel::Keyboard) {
            if (!p.target.secure) {
                label(p.target.name,120,92); label("开放网络",120,127,accent);
                label("确认连接此网络",120,157);
            } else {
                size_t len=strlen(p.password);
                if (len) {
                    snprintf(text,sizeof text,"密码  %u / 63",unsigned(len));
                    label(text,120,54,accent);
                } else label(p.target.name,120,54);
                if (y>=69 && y<197) {
                    int r=(y-69)/32, mid=85+r*32;
                    const char *keys=Panel::keys(p.bank);
                    for (int x=0;x<8 && r*8+x<int(strlen(keys));++x) {
                        int cx=x*30+15;
                        pill(out,y,cx-1,cx+1,mid,13,soft);
                        char key[]={keys[r*8+x],0};
                        label(key,cx,mid);
                    }
                }
                const char *next[]={"ABC","123","符号","abc"};
                label(next[p.bank],30,219,accent);
                label("空格",90,219); label("删除",150,219);
            }
            label("连接",210,219,!p.target.secure || strlen(p.password)>=8 ? mint : rgb(0xb99dac));
        }
    }
}

static void paintFigure(uint16_t *out,int y,const FigureFrame &f,int index) {
    const auto &card=f.cards[index];
    int cx=card.center;
    if (cx<-60 || cx>=300) return;
    unsigned fade=std::min(12,std::abs(cx-120)/10);
    auto tint=figureTint(card.id);
    uint16_t paper=blend(tint,matte,fade);
    uint16_t ink=blend(rgb(0x392b3e),matte,fade);
    boxRow(out,y,cx-57,43,114,rgb(0xd0b6bd));
    boxRow(out,y,cx-57,40,114,blend(edge,sideEdge,fade*2));
    boxRow(out,y,cx-56,41,112,matte);
    boxRow(out,y,cx-53,44,106,paper);
    int row=y-FigureFrame::IconTop;
    auto &icon=*card.icon;
    if (!icon.frames) {
        auto fallback=figureNumber[index];
        fallback.left+=cx-120;
        paintLabel(out,y,103,fallback,ink);
    } else if (row>=0 && row<FigureFrame::IconSize) {
        // Index 1 is the transparent field. Keep index 0 for the white
        // portions of the original sprite, including eyes and highlights.
        uint16_t palette[]={wire(matte),wire(paper),wire(blend(ink,paper,16)),wire(ink)};
        unsigned pose=!index && icon.frames>1 ? f.pose : 0;
        for (unsigned x=0;x<FigureIcon::Size;++x) {
            int left=cx-FigureFrame::IconSize/2+int(x)*FigureFrame::Scale;
            unsigned dot=icon.pixel(pose,x,row/FigureFrame::Scale);
            if (dot!=1) span(out,left,left+FigureFrame::Scale,palette[dot]);
        }
    }
    if (card.id==f.inserted || card.id==f.pending) {
        int x=cx+46, dy=y-51;
        pill(out,y,x,x,51,12,matte);
        pill(out,y,x,x,51,10,accent);
        if (card.id==f.pending) {
            for (int dx : {-4,0,4}) pill(out,y,x+dx,x+dx,51,1,matte);
        } else if (dy>=-4 && dy<=4) {
            pill(out,y,x+3-dy,x+3-dy,y,1,matte);
            if (dy>=0) pill(out,y,x-5+dy,x-5+dy,y,1,matte);
        }
    }
}

void figureDrawRows(void *context,unsigned top,unsigned rows,uint16_t *out) {
    const auto &f=*static_cast<const FigureFrame*>(context);
    constexpr auto light=rgb(0xf6e5e7);
    auto id=f.cards[0].id;
    bool remove=f.inserted==id || f.pending==id;
    for (unsigned screen=top;screen<top+rows;++screen,out+=W) {
        if (screen<f.top) {
            f.gameRow(screen,out);
            continue;
        }
        int y=int(screen-f.top);
        paintBackdrop(out,y);
        if (y<FigurePicker::Header) {
            pill(out,y,108,132,4,1,sideEdge);
            paintLabel(out,y,28,figureTitle,primary);
            auto number=figureNumber[0];
            number.left=18;
            paintLabel(out,y,26,number,accent);
            pill(out,y,214,214,21,13,light);
            if (std::abs(y-21)<=5) {
                int delta=y-21;
                pill(out,y,214-delta,214-delta,y,1,secondary);
                pill(out,y,214+delta,214+delta,y,1,secondary);
            }
        } else if (y<158) {
            for (int i=0;i<f.count;++i) paintFigure(out,y,f,i);
        } else if (y<FigurePicker::Footer) {
            paintLabel(out,y,177,figureName,primary);
            if (f.total>1 && y>=188 && y<=192) for (int i=0;i<f.total;++i) {
                int x=120+(2*i+1-f.total)*(f.total>18 ? 4 : 5);
                if (i==f.selected) pill(out,y,x-2,x+2,190,2,accent);
                else pill(out,y,x,x,190,1,sideEdge);
            }
        } else {
            pill(out,y,FigurePicker::ActionLeft+16,FigurePicker::ActionRight-16,218,16,remove ? light : accent);
            paintLabel(out,y,224,figureAction,remove ? primary : matte);
        }
    }
}

void menuDrawRows(void *context,unsigned top,unsigned rows,uint16_t *out) {
    const auto &f=*static_cast<const MenuFrame*>(context);
    for (int y=int(top); y<int(top+rows); ++y,out+=W) {
        paintBackdrop(out,y);
        if (!f.unopened && y>=14 && y<30) for (int x=0;x<32;++x) {
            unsigned a=bow[y-14][x];
            if (a) inkPixel(out,104+x,accent,a);
        }
        paintLabel(out,y,196+giftSlide,nameLabel,primary);
        paintLabel(out,y,214,detailLabel,secondary);
        if (f.progress>=0 && y>=237) span(out,f.progress-14,f.progress+14,wire(accent));
        else if (y>=229+giftSlide && y<232+giftSlide) {
            int n=std::min(9,f.total), start=std::clamp(f.selected-4,0,std::max(0,f.total-n));
            for (int i=0;i<n;++i) {
                int x=120+(2*i-n+1)*5, half=(i+start==f.selected)?4:1;
                span(out,x-half,x+half,wire(i+start==f.selected ? accent : sideEdge));
                unsigned a=y==230+giftSlide ? 24 : 8;
                inkPixel(out,x-half-1,i+start==f.selected ? accent : sideEdge,a);
                inkPixel(out,x+half,i+start==f.selected ? accent : sideEdge,a);
            }
        }
        for (int i=0;i<f.count;++i) {
            const auto &card=f.cards[i];
            if (giftSlide && !card.selected) {
                if (giftSlide<64) {
                    MenuCard side=card;
                    side.center+=card.center<120 ? -giftSlide : giftSlide;
                    if (side.giftFrame<0) paintCard(side,y,out);
                    else paintGift(side,y,out);
                }
                continue;
            }
            if (card.giftFrame>SwitcherMotion::RibbonFrames) {
                MenuCard icon=card;
                icon.size=scale;
                icon.top=(240-scale)/2;
                paintGift(card,y,out,rearPaper);
                paintCard(icon,y,out);
                paintGift(card,y,out);
                continue;
            }
            // The ribbon artwork is centred at y=102; the game card at 103.
            // Both must meet the unfolded sheet exactly at y=120.
            int row=y;
            if (giftSlide) row-=card.giftFrame>=0 ? (18*giftSlide+32)/64
                : ((240-card.size)*17*giftSlide+3584)/7168;
            if (card.giftFrame<0) paintCard(card,row,out);
            if (card.giftFrame>=0 && row>=0) paintGift(card,row,out);
        }
    }
}
