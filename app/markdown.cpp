#include "interface.h"
#include "code-highlight.h"
#include "imgui_internal.h"
#include <algorithm>
#include <cctype>
#include <cfloat>

namespace ui {
namespace {
using View = std::string_view;
bool space(char c) { return c==' ' || c=='\t'; }
bool word(char c) { return std::isalnum(static_cast<unsigned char>(c)) || static_cast<unsigned char>(c)>=128; }
size_t run(View s,char c) { return std::min(s.size(),s.find_first_not_of(c)); }
View trim(View s) {
    while (!s.empty() && space(s.front())) s.remove_prefix(1);
    while (!s.empty() && space(s.back())) s.remove_suffix(1);
    return s;
}
bool rule(View s) {
    if (s.empty() || (s[0]!='-' && s[0]!='*' && s[0]!='_')) return false;
    int count=0;
    for (char c : s) {
        if (c==s[0]) ++count;
        else if (!space(c)) return false;
    }
    return count>=3;
}

// Offsets refer to this frame's readable text, independently of line wrapping.
struct Reader {
    App::Selection& selection;
    ImGuiID id;
    bool tracking;
    std::string text;
    float best=FLT_MAX;
    size_t hit=0;
    bool inside=false;
    Reader(App& app,ImGuiID key) : selection(app.selection),id(key),
        tracking(selection.owner==id || ImGui::IsMouseClicked(0)) {}
    void append(View value) { if (tracking) text.append(value); }
    void glyphs(ImFont* face,float size,ImVec2 pos,float width,View value,size_t start) {
        if (!tracking || value.empty()) return;
        auto* draw=ImGui::GetWindowDrawList();
        const ImVec2 m=ImGui::GetIO().MousePos, a=draw->GetClipRectMin(), b=draw->GetClipRectMax();
        bool hovered=ImGui::IsWindowHovered() && m.x>=a.x && m.y>=a.y && m.x<b.x && m.y<b.y;
        const float dx=std::max({pos.x-m.x,m.x-pos.x-width,0.f});
        const float dy=std::max({pos.y-m.y,m.y-pos.y-size,0.f});
        const bool drag=selection.owner==id && ImGui::IsMouseDown(0);
        if ((hovered || drag) && (drag || (dx<2 && dy<size*.12f)) &&
            pos.x+width>=a.x && pos.x<b.x && pos.y+size>=a.y && pos.y<b.y) {
            const float score=dy*dy*64+dx*dx;
            if (score<best) {
                best=score;
                auto p=value.data(), end=p+value.size(); float x=pos.x;
                while (p<end) {
                    unsigned cp;
                    const auto next=p+std::max(1,ImTextCharFromUtf8(&cp,p,end));
                    float advance=face->CalcTextSizeA(size,FLT_MAX,0,p,next).x;
                    if (m.x<x+advance*.5f) break;
                    p=next; x+=advance;
                }
                hit=start+static_cast<size_t>(p-value.data());
                inside=hovered && dx<2 && dy<size*.12f;
            }
        }
        if (selection.owner!=id) return;
        const auto [lo,hi]=std::minmax(selection.anchor,selection.caret);
        const size_t end=start+value.size();
        if (hi<=start || lo>=end || hi==lo) return;
        auto x_at=[&](size_t i) {
            return pos.x+face->CalcTextSizeA(size,FLT_MAX,0,value.data(),
                value.data()+(std::clamp(i,start,end)-start)).x;
        };
        draw->AddRectFilled({x_at(lo),pos.y},{x_at(hi),pos.y+size},IM_COL32(77,96,117,255));
    }
    void finish() {
        if (!tracking) return;
        if (selection.owner==id && !View(text).starts_with(selection.prefix)) selection={};
        if (inside && ImGui::IsMouseClicked(0))
            selection={id,hit,hit,{}};
        if (selection.owner!=id) return;
        selection.frame=ImGui::GetFrameCount();
        if (best!=FLT_MAX && ImGui::IsMouseDown(0)) selection.caret=hit;
        auto [lo,hi]=std::minmax(selection.anchor,selection.caret);
        if (hi>text.size()) { selection={}; return; }
        if (selection.prefix.size()!=hi) selection.prefix.assign(text.data(),hi);
        if (lo<hi && ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) &&
            !ImGui::GetIO().WantTextInput && ImGui::Shortcut(ImGuiMod_Ctrl|ImGuiKey_C))
            ImGui::SetClipboardText(text.substr(lo,hi-lo).c_str());
    }
};

struct Flow {
    App& app;
    Reader& reader;
    ImDrawList* draw = ImGui::GetWindowDrawList();
    ImFont* base = ImGui::GetFont();
    ImVec2 origin = ImGui::GetCursorScreenPos();
    float width, normal=ImGui::GetFontSize(), size=normal;
    float x=0, y=0, indent=0;
    ImU32 ink=ImGui::GetColorU32(ImGuiCol_Text);
    Flow(App& a,float w,Reader& r) : app(a),reader(r),width(std::max(w,1.f)) {}
    bool code_block=false, literal=false, measuring=false;
    void newline() { y+=size*1.12f; x=indent; }
    void span(View text, ImFont* style=nullptr, bool code=false) {
        size_t offset=reader.text.size();
        if (!measuring) reader.append(text);
        ImFont* chosen=style ? style : base;
        while (!text.empty()) {
            const bool blank=space(text[0]);
            size_t n=0;
            ImFont* face=chosen;
            while (n<text.size() && space(text[n])==blank) {
                unsigned cp; int len=ImTextCharFromUtf8(&cp,text.data()+n,text.data()+text.size());
                ImFont* font=cp>=128 && chosen!=base && !chosen->IsGlyphInFont(cp) ? base : chosen;
                if (n && font!=face) break;
                face=font;
                n+=std::max(1,len);
            }
            View piece=text.substr(0,n);
            text.remove_prefix(n);
            size_t start=offset; offset+=n;
            if (blank && x==indent && !code) continue;
            const char* p=piece.data();
            const char* end=p+piece.size();
            while (p<end) {
                const char* stop;
                float advance=face->CalcTextSizeA(size,std::max(1.f,width-x)+.01f,0,p,end,&stop).x;
                if (stop<end && x>indent && !code_block) {
                    newline();
                    if (blank && !code) break;
                    continue;
                }
                if (stop==p) {
                    unsigned cp;
                    stop=p+std::max(1,ImTextCharFromUtf8(&cp,p,end));
                    advance=face->CalcTextSizeA(size,FLT_MAX,0,p,stop).x;
                }
                ImVec2 pos{origin.x+x,origin.y+y};
                if (!measuring) {
                    if (code && !code_block && !literal) draw->AddRectFilled(pos,{pos.x+advance,pos.y+size},IM_COL32(49,50,52,255));
                    reader.glyphs(face,size,pos,advance,{p,static_cast<size_t>(stop-p)},start+(p-piece.data()));
                    draw->AddText(face,size,pos,ink,p,stop);
                }
                x+=advance;
                p=stop;
                if (p<end) newline();
            }
        }
    }
};

// Resolve paired delimiters before drawing so an unfinished stream keeps its
// literal markers. Code spans are opaque while surrounding emphasis is paired.
void inline_text(Flow& f,View line,ImFont* plain) {
    struct Part { View text; int toggle=0; bool code=false; };
    if (line.find_first_of("\\`*_")==View::npos) { f.span(line,plain); return; }
    std::vector<Part> parts;
    std::array<std::optional<size_t>,4> open{};
    size_t start=0;
    auto preceding=[&](size_t end) {
        if (end>start) parts.push_back({line.substr(start,end-start)});
    };
    for (size_t i=0;i<line.size();) {
        const char c=line[i];
        if (c=='\\' && i+1<line.size() && std::ispunct(static_cast<unsigned char>(line[i+1]))) {
            preceding(i);
            parts.push_back({line.substr(i+1,1)});
            start=i+=2;
            continue;
        }
        if (c!='`' && c!='*' && c!='_') { ++i; continue; }
        const size_t n=run(line.substr(i),c);
        if (c=='`') {
            size_t end=i+n;
            for (;;) {
                end=line.find('`',end);
                if (end==View::npos) break;
                const size_t ticks=run(line.substr(end),'`');
                if (ticks==n) break;
                end+=ticks;
            }
            if (end==View::npos) { i+=n; continue; }
            preceding(i);
            parts.push_back({line.substr(i+n,end-i-n),0,true});
            start=i=end+n;
            continue;
        }
        if (n>2) { i+=n; continue; }
        preceding(i);
        const int slot=int((c=='_' ? 2 : 0)+n-1);
        const bool closes=i && !space(line[i-1]) && (c!='_' || i+n==line.size() || !word(line[i+n]));
        const bool opens=i+n<line.size() && !space(line[i+n]) && (c!='_' || !i || !word(line[i-1]));
        parts.push_back({line.substr(i,n)});
        if (closes && open[slot]) {
            parts[*open[slot]].toggle=parts.back().toggle=1<<slot;
            open[slot].reset();
        } else if (opens) open[slot]=parts.size()-1;
        start=i+=n;
    }
    preceding(line.size());
    int active=0;
    for (const auto& part : parts) {
        if (part.toggle) active^=part.toggle;
        else {
            ImFont* style=plain;
            if (active & (2|8)) style=f.app.bold;
            else if (active) style=f.app.italic;
            f.span(part.text,part.code ? f.app.mono : style,part.code);
        }
    }
}

View take_line(View& source) {
    size_t end=source.find('\n');
    View line=source.substr(0,end);
    source=end==View::npos ? View{} : source.substr(end+1);
    if (line.ends_with('\r')) line.remove_suffix(1);
    return line;
}

struct Horizontal {
    ImGuiID id=ImGui::GetID("scroll");
    float width,content,offset;
    Horizontal(float w,float c) : width(w),content(c),
        offset(std::clamp(ImGui::GetStateStorage()->GetFloat(id),0.f,std::max(0.f,c-w))) {}
    void finish(Flow& f) {
        if (content<=width) return;
        ImVec2 a{f.origin.x,f.origin.y+f.y};
        const float height=ImGui::GetStyle().ScrollbarSize;
        ImRect box(a,{a.x+width,a.y+height});
        ImS64 x=static_cast<ImS64>(offset);
        if (ImGui::IsRectVisible(box.Min,box.Max)) {
            ImGui::ScrollbarEx(box,id,ImGuiAxis_X,&x,static_cast<ImS64>(width),static_cast<ImS64>(std::ceil(content)));
            ImGui::GetStateStorage()->SetFloat(id,static_cast<float>(x));
        }
        f.y+=height;
    }
};

void fenced(Flow& f,View info,View code) {
    const float pad=f.normal*.65f, top=f.origin.y+f.y;
    float content=0;
    int rows=0;
    const auto face=f.app.mono ? f.app.mono : f.base;
    Flow probe(f.app,FLT_MAX,f.reader);
    probe.measuring=probe.code_block=true;
    for (View rest=code;!rest.empty();++rows) {
        auto line=take_line(rest);
        probe.x=0;
        probe.span(line,face,true);
        content=std::max(content,probe.x);
    }
    const float header=f.size*1.85f, line_height=f.size*1.12f;
    const float height=header+2*pad+std::max(rows,1)*line_height;
    const ImVec2 a{f.origin.x,top}, b{a.x+f.width,top+height};
    f.draw->AddRectFilled(a,b,IM_COL32(23,24,26,255),pad*.65f);
    f.draw->AddLine({a.x,a.y+header},{b.x,a.y+header},IM_COL32(54,55,58,255));
    auto name=info.substr(0,info.find_first_of(" \t"));
    std::string lang(name);
    for (auto& c:lang) c=static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    const float button_width=ImGui::CalcTextSize("Copy code").x+2*ImGui::GetStyle().FramePadding.x;
    f.draw->PushClipRect(a,{std::max(a.x,b.x-button_width-pad),a.y+header},true);
    if (!name.empty()) f.draw->AddText(f.app.secondary ? f.app.secondary : f.base,f.size*.85f,
        {a.x+pad,a.y+(header-f.size*.85f)/2},IM_COL32(177,179,184,255),name.data(),name.data()+name.size());
    f.draw->PopClipRect();
    ImGui::SetCursorScreenPos({b.x-button_width-pad,a.y+(header-f.size)/2});
    if (ImGui::SmallButton("Copy code")) ImGui::SetClipboardText(std::string(code).c_str());

    Horizontal scroll(f.width,content+2*pad);
    Flow body(f.app,FLT_MAX,f.reader);
    body.code_block=true;
    body.origin={a.x+pad-scroll.offset,top+header+pad};
    f.draw->PushClipRect({a.x+pad,top+header},{b.x-pad,b.y},true);
    syntax::Lexer lexer{syntax::language(lang)};
    constexpr ImU32 palette[]={IM_COL32(219,221,224,255),IM_COL32(184,166,209,255),
        IM_COL32(166,193,169,255),IM_COL32(213,182,147,255),IM_COL32(148,153,158,255),IM_COL32(179,190,204,255)};
    while (!code.empty()) {
        View raw=code;
        View line=take_line(code);
        lexer.line(line,[&](View token,syntax::Token style) {
            body.ink=palette[static_cast<int>(style)]; body.span(token,face,true);
        });
        if (raw.find('\n')!=View::npos) body.reader.append("\n");
        body.newline();
    }
    f.draw->PopClipRect();
    f.y+=height; scroll.finish(f); f.y+=pad*.5f;
}

using Cells=std::vector<View>;
Cells split_row(View line) {
    Cells cells;
    // A new block interrupts the table before inline cell syntax is interpreted.
    if (run(line,' ')>3 || line.starts_with('\t')) return {};
    line=trim(line);
    auto hashes=run(line,'#');
    if (line.starts_with('>') || (hashes && hashes<=6 && hashes<line.size() && space(line[hashes])) ||
        run(line,'`')>=3 || run(line,'~')>=3 ||
        (line.size()>1 && (line[0]=='*' || line[0]=='-' || line[0]=='+') && space(line[1]))) return {};
    size_t start=0;
    bool pipe=false;
    for (size_t i=0;i<line.size();) {
        char c=line[i];
        if (c=='\\' && i+1<line.size()) { i+=2; continue; }
        if (c=='`') {
            auto ticks=run(line.substr(i),c);
            size_t next=i+ticks;
            while ((next=line.find(c,next))!=View::npos) {
                auto closing=run(line.substr(next),c); next+=closing;
                if (closing==ticks) break;
            }
            i=next==View::npos ? i+ticks : next;
            continue;
        }
        if (c=='|') {
            pipe=true;
            if (i || start) cells.push_back(trim(line.substr(start,i-start)));
            start=i+1;
        }
        ++i;
    }
    if (!pipe) return {};
    if (start<line.size()) cells.push_back(trim(line.substr(start)));
    return cells;
}

bool table(Flow& f,View line,View& source) {
    if (line.find('|')==View::npos || source.empty()) return false;
    View rest=source;
    auto separator=split_row(take_line(rest));
    if (separator.empty()) return false;
    std::vector<int> alignment;
    for (auto cell:separator) {
        bool left=cell.starts_with(':'),right=cell.ends_with(':');
        if (left) cell.remove_prefix(1);
        if (right && !cell.empty()) cell.remove_suffix(1);
        if (cell.size()<3 || cell.find_first_not_of('-')!=View::npos) return false;
        alignment.push_back(right ? (left ? 1 : 2) : 0);
    }
    auto header=split_row(line);
    if (header.size()!=alignment.size()) return false;
    std::vector<Cells> rows;
    rows.push_back(std::move(header));
    while (!rest.empty()) {
        auto next=rest;
        auto row=split_row(take_line(next));
        if (row.size()!=alignment.size()) break;
        rows.push_back(std::move(row)); rest=next;
    }
    source=rest;
    float pad=f.normal*.55f;
    std::vector<float> widths(alignment.size(),f.normal*3);
    std::vector<float> measured;
    for (const auto& row:rows) for (size_t i=0;i<row.size();++i) {
        Flow probe(f.app,FLT_MAX,f.reader);
        probe.measuring=true;
        inline_text(probe,row[i],&row==&rows.front() ? f.app.bold : nullptr);
        measured.push_back(probe.x);
        widths[i]=std::max(widths[i],std::min(std::ceil(probe.x)+1,f.normal*19)+2*pad);
    }
    float total=0;
    for (float w:widths) total+=w;
    Horizontal scroll(f.width,total);
    const float left=f.origin.x-scroll.offset;
    f.draw->PushClipRect({f.origin.x,f.origin.y+f.y},{f.origin.x+f.width,FLT_MAX},true);
    size_t index=0;
    for (const auto& row:rows) {
        float x=left, height=f.size*1.12f;
        bool heading=&row==&rows.front();
        for (size_t i=0;i<row.size();++i) {
            float room=widths[i]-2*pad;
            Flow cell(f.app,room,f.reader);
            cell.origin={x+pad,f.origin.y+f.y+pad*.6f};
            // Align short cells as a unit. Wrapped cells retain a common left margin.
            auto face=heading && f.app.bold ? f.app.bold : f.base;
            float natural=measured[index++];
            if (natural<room) cell.origin.x+=(room-natural)*(.5f*alignment[i]);
            f.draw->PushClipRect({x,cell.origin.y},{x+widths[i],FLT_MAX},true);
            inline_text(cell,row[i],face); cell.newline();
            f.draw->PopClipRect();
            height=std::max(height,cell.y); x+=widths[i];
            if (i+1<row.size()) f.reader.append("\t");
        }
        f.y+=height+pad*1.2f;
        f.draw->AddLine({left,f.origin.y+f.y},{left+total,f.origin.y+f.y},
            heading ? IM_COL32(91,92,95,255) : IM_COL32(55,56,58,255));
        f.reader.append("\n");
    }
    f.draw->PopClipRect();
    scroll.finish(f); f.y+=pad*.5f;
    return true;
}

}

void markdown(App& app,const char* channel,View source,float width,bool user) {
    ImGui::PushID(channel);
    auto id=ImGui::GetID("text");
    if (source.empty()) {
        if (app.selection.owner==id) app.selection={};
        ImGui::PopID();
        return;
    }
    auto& cached=app.message_sizes[id];
    auto start=ImGui::GetCursorScreenPos();
    const float font_size=ImGui::GetFontSize();
    if (cached.width==width && cached.font_size==font_size && cached.source==source &&
        app.selection.owner!=id && !ImGui::IsRectVisible({width,cached.height})) {
        ImGui::Dummy({width,cached.height}); ImGui::PopID(); return;
    }
    if (cached.source!=source) {
        if (app.selection.owner==id && !source.starts_with(cached.source)) app.selection={};
        cached.source=source;
    }
    cached.width=width; cached.font_size=font_size;
    Reader reader(app,id);
    Flow f(app,width,reader);
    const float pad=user ? 16*ImGui::GetStyle().FontScaleDpi : 0, vertical=user ? font_size*.57f : 0;
    f.origin.x+=pad; f.origin.y+=vertical;
    f.width=std::max(1.f,width-2*pad);
    ImDrawListSplitter layers;
    if (user) { layers.Split(f.draw,2); layers.SetCurrentChannel(f.draw,1); }
    int block=0;
    while (!source.empty()) {
        View raw=source;
        View line=take_line(source);
        if (user) {
            f.literal=true; f.span(line,nullptr,true); f.newline();
            if (raw.find('\n')!=View::npos) reader.append("\n");
            continue;
        }
        f.indent=f.x=0;
        f.size=f.normal;
        size_t leading=run(line,' ');
        View body=leading<=3 ? line.substr(leading) : line;
        char first=body.empty() ? 0 : body.front();
        size_t length=first=='`' || first=='~' ? run(body,first) : 0;
        if (length>=3 && (first!='`' || body.substr(length).find('`')==View::npos)) {
            View payload=source,rest=source;
            while (!rest.empty()) {
                View before=rest;
                View candidate=take_line(rest);
                auto indent=run(candidate,' ');
                if (indent>3) continue;
                candidate.remove_prefix(indent);
                auto n=run(candidate,first);
                if (n>=length && trim(candidate.substr(n)).empty()) {
                    payload=source.substr(0,source.size()-before.size()); break;
                }
            }
            source=rest;
            ImGui::PushID(block++); fenced(f,trim(body.substr(length)),payload); ImGui::PopID();
            continue;
        }
        ImGui::PushID(block++);
        bool tabular=table(f,line,source);
        ImGui::PopID();
        if (tabular) continue;
        if (trim(line).empty()) { reader.append("\n"); f.y+=f.normal*.55f; continue; }
        if (rule(body)) {
            f.y+=f.normal*.5f;
            f.draw->AddLine({f.origin.x,f.origin.y+f.y},{f.origin.x+f.width,f.origin.y+f.y},
                ImGui::GetColorU32(ImGuiCol_Separator));
            f.y+=f.normal*.6f; continue;
        }
        ImFont* face=nullptr;
        size_t hashes=run(body,'#');
        bool quote=body.starts_with('>');
        if (quote) { body.remove_prefix(1); body=trim(body); f.x=f.indent=f.normal*.8f; }
        else if (hashes>0 && hashes<=6 && (hashes==body.size() || space(body[hashes]))) {
            body=trim(body.substr(hashes));
            size_t last=body.find_last_not_of('#');
            if (last!=View::npos && space(body[last])) body=trim(body.substr(0,last));
            f.size*=hashes==1 ? 1.45f : hashes==2 ? 1.28f : 1.12f;
            face=app.bold; f.y+=f.normal*.2f;
        } else {
            size_t digits=std::min(body.find_first_not_of("0123456789"),body.size());
            bool ordered=digits && digits<=9 && digits+1<body.size() &&
                (body[digits]=='.' || body[digits]==')') && space(body[digits+1]);
            bool bullet=body.size()>=2 && (first=='*' || first=='-' || first=='+') && space(body[1]);
            if (ordered || bullet) {
                size_t marker=ordered ? digits+1 : 1;
                f.span(ordered ? body.substr(0,marker) : View("•"));
                reader.append(" "); f.indent=f.x+=f.normal*.45f; body=trim(body.substr(marker));
            }
        }
        float top=f.y;
        inline_text(f,body,face); f.newline(); if (!source.empty()) reader.append("\n");
        if (quote) f.draw->AddLine({f.origin.x+2,f.origin.y+top},{f.origin.x+2,f.origin.y+f.y},
            ImGui::GetColorU32(ImGuiCol_TextDisabled),2);
    }
    cached.height=f.y+2*vertical;
    if (user) {
        layers.SetCurrentChannel(f.draw,0);
        f.draw->AddRectFilled(start,{start.x+width,start.y+cached.height},IM_COL32(44,45,46,255),pad*.875f);
        layers.Merge(f.draw);
    }
    reader.finish();
    ImGui::SetCursorScreenPos(start);
    ImGui::Dummy({width,cached.height});
    ImGui::PopID();
}
} // namespace ui
