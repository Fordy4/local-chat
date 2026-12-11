#include "interface.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace ui {
namespace {
using namespace ImGui;
constexpr ImU32 side = IM_COL32(25, 26, 27, 255);
constexpr ImU32 surface = IM_COL32(44, 45, 46, 255);
constexpr ImU32 edge = IM_COL32(57, 58, 59, 255);
constexpr ImU32 quiet = IM_COL32(164, 164, 161, 255);
constexpr ImU32 clear = IM_COL32(0, 0, 0, 0);

float px(float logical) { return logical * GetStyle().FontScaleDpi; }
ImVec2 size(float w, float h) { return {px(w), px(h)}; }
void at(float x, float y) { SetCursorPos({x, y}); }
void gap(float h) { Dummy({0, px(h)}); }

enum class Mark { panel, edit, more, gear, down, latest, right, send, stop, copy, chat, model };

void icon(Mark mark, ImVec2 center, float extent, ImU32 color) {
    auto* d = GetWindowDrawList();
    const float s = extent / 24;
    auto p = [&](float x, float y) { return ImVec2(center.x+(x-12)*s, center.y+(y-12)*s); };
    auto line = [&](float x, float y, float a, float b) { d->AddLine(p(x,y), p(a,b), color, 1.65f*s); };
    auto rect = [&](float x, float y, float a, float b) { d->AddRect(p(x,y),p(a,b),color,2.4f*s,0,1.65f*s); };
    switch (mark) {
    case Mark::panel: rect(2,4,22,20); line(9,4,9,20); break;
    case Mark::edit: rect(3,5,17,21); line(9,15,20,4); line(17,4,20,7); break;
    case Mark::more: for (int x : {5,12,19}) d->AddCircleFilled(p(static_cast<float>(x),12),1.4f*s,color); break;
    case Mark::gear:
        d->AddCircle(p(12,12),7*s,color,16,1.65f*s);
        d->AddCircle(p(12,12),2.5f*s,color,12,1.65f*s);
        for (int i=0; i<8; ++i) {
            float x=std::cos(i*.785398f), y=std::sin(i*.785398f);
            line(12+7*x,12+7*y,12+9*x,12+9*y);
        }
        break;
    case Mark::down: line(6,9,12,15); line(12,15,18,9); break;
    case Mark::latest: line(12,4,12,20); line(12,20,5,13); line(12,20,19,13); break;
    case Mark::right: line(9,6,15,12); line(15,12,9,18); break;
    case Mark::send: line(12,20,12,4); line(12,4,5,11); line(12,4,19,11); break;
    case Mark::stop: d->AddRectFilled(p(6,6),p(18,18),color,2*s); break;
    case Mark::copy: rect(8,8,20,21); line(4,16,4,4); line(4,4,15,4); break;
    case Mark::chat:
        d->AddRect(p(3,4),p(21,18),color,4*s,0,1.4f*s);
        line(7,18,7,21); line(7,21,12,18); line(7,10,17,10); line(7,13,13,13); break;
    case Mark::model:
        line(12,3,21,8); line(21,8,21,16); line(21,16,12,21); line(12,21,3,16);
        line(3,16,3,8); line(3,8,12,3); line(3,8,12,13); line(12,13,21,8); line(12,13,12,21); break;
    }
}

bool control(const char* id, Mark mark, ImVec2 bounds, const char* label = nullptr, ImU32 fill = clear) {
    PushStyleColor(ImGuiCol_Button, fill);
    const bool pressed = Button(id, bounds);
    PopStyleColor();
    const auto p = GetItemRectMin();
    ImVec2 center{p.x + (label ? px(21) : bounds.x/2), p.y+bounds.y/2};
    auto ink = GetColorU32(ImGuiCol_Text);
    icon(mark, center, px(17), ink);
    if (label) GetWindowDrawList()->AddText({p.x+px(40),center.y-GetFontSize()/2},ink,label);
    return pressed;
}
void hint(const char* text) {
    if (IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) SetTooltip("%s", text);
}
void caption(ImFont* font, const char* text) {
    PushFont(font, 13);
    TextColored(ColorConvertU32ToFloat4(quiet), "%s", text);
    PopFont();
}
void heading(const char* text, float font_size) {
    PushFont(nullptr, font_size);
    TextUnformatted(text);
    PopFont();
}

enum class Dialog { none, settings, rename, erase };
Dialog sidebar(App& app, float width, float height) {
    Dialog dialog = Dialog::none;
    at(px(20), px(22));
    heading("Conversations", 18);
    BeginDisabled(app.busy());
    at(px(12), px(60));
    BeginDisabled(!app.storage_error.empty());
    if (control("##new", Mark::edit, {width-px(24),px(39)}, "New chat", surface)) app.new_chat();
    EndDisabled();
    at(px(10), px(119));
    BeginChild("threads", {width-px(20),height-px(183)},0,ImGuiWindowFlags_NoBackground);
    bool pin_changed = false;
    for (bool pinned : {true, false}) {
        if (pin_changed) break;
        if (std::none_of(app.threads.begin(),app.threads.end(),[&](auto& t){return t.pinned == pinned;})) continue;
        SetCursorPosX(px(10));
        caption(app.secondary, pinned ? "Pinned" : "Chats");
        for (auto& t : app.threads) {
            if (t.pinned != pinned) continue;
            PushID(t.id);
            float w = GetContentRegionAvail().x;
            float h = px(35);
            const auto origin = GetCursorScreenPos();
            const bool selected = t.id == app.selected;
            const bool hover = IsMouseHoveringRect(origin,{origin.x+w,origin.y+h}) && IsWindowHovered();
            if (selected || hover) GetWindowDrawList()->AddRectFilled(origin,{origin.x+w,origin.y+h},
                selected ? IM_COL32(49,50,51,255) : surface,px(7));
            if (InvisibleButton("select", {w-px(32),h}, ImGuiButtonFlags_EnableNav)) app.select(t.id);
            GetWindowDrawList()->PushClipRect(origin,{origin.x+w-px(34),origin.y+h},true);
            GetWindowDrawList()->AddText({origin.x+px(10),origin.y+(h-GetFontSize())/2},
                GetColorU32(ImGuiCol_Text),t.title.c_str());
            GetWindowDrawList()->PopClipRect();
            SameLine(0,0);
            BeginDisabled(!app.storage_error.empty());
            if (control("##actions",Mark::more,{px(32),h})) OpenPopup("actions");
            if (BeginPopup("actions")) {
                if (MenuItem("Rename")) {
                    app.editing = t.id;
                    std::snprintf(app.name.data(),app.name.size(),"%s",t.title.c_str());
                    dialog = Dialog::rename;
                }
                if (MenuItem(pinned ? "Unpin" : "Pin")) { t.pinned = !pinned; app.save_thread(t); pin_changed = true; }
                if (MenuItem("Delete…")) { app.editing = t.id; dialog = Dialog::erase; }
                EndPopup();
            }
            EndDisabled();
            PopID();
        }
        gap(9);
    }
    EndChild();
    at(px(12),height-px(50));
    if (control("##settings",Mark::gear,{width-px(24),px(38)},"Settings")) dialog = Dialog::settings;
    EndDisabled();
    return dialog;
}

void header(App& app, float left, float width) {
    at(left+px(14),px(11));
    if (control("##toggle",Mark::panel,size(36,34))) { app.sidebar = !app.sidebar; app.save_settings(); }
    hint("Toggle sidebar");
    SameLine(0,px(4));
    BeginDisabled(app.busy() || !app.storage_error.empty());
    const auto selected_name = app.model_name(app.current().model);
    const float button_w = std::clamp(width-px(178),px(124),px(268));
    const bool menu = control("##model",Mark::model,{button_w,px(34)},nullptr,surface);
    const auto origin = GetItemRectMin(), p = GetItemRectMax();
    // Paint a clipped model name independently of its ImGui ID.
    GetWindowDrawList()->AddRectFilled(origin,p,surface,px(7));
    icon(Mark::model,{origin.x+px(19),origin.y+px(17)},px(17),GetColorU32(ImGuiCol_Text));
    GetWindowDrawList()->PushClipRect(origin,{p.x-px(30),p.y},true);
    GetWindowDrawList()->AddText({origin.x+px(38),origin.y+(px(34)-GetFontSize())/2},GetColorU32(ImGuiCol_Text),
        selected_name.empty() ? "Select model" : selected_name.c_str());
    GetWindowDrawList()->PopClipRect();
    icon(Mark::down,{p.x-px(16),p.y-px(17)},px(13),quiet);
    if (menu) OpenPopup("models");
    if (BeginPopup("models")) {
        if (MenuItem("Open local GGUF…")) app.browse_requested = true;
        if (!app.registry.empty()) Separator();
        Path remove, select;
        for (auto& model : app.registry) {
            PushID(&model);
            if (Selectable("##entry",false,0,{px(220),0})) select = model.path;
            const auto pos = GetItemRectMin();
            GetWindowDrawList()->PushClipRect(pos,GetItemRectMax(),true);
            GetWindowDrawList()->AddText({pos.x+px(4),pos.y+px(2)},GetColorU32(ImGuiCol_Text),model.name.c_str());
            GetWindowDrawList()->PopClipRect();
            SameLine();
            if (SmallButton("Remove")) remove = model.path;
            PopID();
        }
        if (!remove.empty()) app.remove_model(remove);
        if (!select.empty()) app.choose(std::move(select));
        if (app.resident && MenuItem("Unload model")) app.unload();
        EndPopup();
    }
    EndDisabled();
    PushFont(app.secondary,13);
    auto status_text = app.status();
    const char* status = status_text.c_str();
    const float label = CalcTextSize(status).x;
    const float x = left+width-label-px(21);
    at(x,px(28)-GetFontSize()/2);
    GetWindowDrawList()->AddCircleFilled({GetCursorScreenPos().x-px(10),GetCursorScreenPos().y+GetFontSize()/2},px(3),quiet);
    TextColored(ColorConvertU32ToFloat4(quiet),"%s",status);
    if (!app.storage_error.empty()) hint(app.storage_error.c_str());
    PopFont();
}

void empty_state(App& app, float w, float h) {
    const auto start = GetCursorScreenPos();
    const ImVec2 center{start.x+w/2,start.y+h*.46f-px(35)};
    GetWindowDrawList()->AddCircleFilled(center,px(25),surface);
    icon(Mark::chat,center,px(27),GetColorU32(ImGuiCol_Text));
    auto centered = [&](const char* text, float y, ImFont* font, float font_size, ImU32 color) {
        PushFont(font,font_size);
        GetWindowDrawList()->AddText({center.x-CalcTextSize(text).x/2,center.y+px(y)},color,text);
        PopFont();
    };
    centered("Start a conversation",40,nullptr,26,GetColorU32(ImGuiCol_Text));
    centered(app.current().model.empty() ? "Select a local GGUF to begin." : "Write your first message below.",82,app.secondary,15,quiet);
}

void messages(App& app, Thread& t, float left, float width, float height) {
    if (app.viewed_chat!=t.id) {
        app.viewed_chat=t.id;
        app.message_sizes.clear();
        app.selection={};
        app.jump_to_latest=false;
    }
    const float pad = px(24);
    at(left,px(57));
    PushID(t.id);
    BeginChild("history",{width,height});
    const float avail = GetContentRegionAvail().x;
    const float column = std::min(px(698),avail-2*pad);
    const float inset = (avail-column)/2;
    const bool follow = GetScrollY() >= GetScrollMaxY()-px(2) && !(IsWindowHovered() && GetIO().MouseWheel > 0);
    if (t.turns.empty() && app.status_detail.empty() && t.notice.empty()) empty_state(app,avail,height);
    else {
        gap(13);
        int index = 0;
        for (auto& stored : t.turns) {
            const bool last = &stored == &t.turns.back();
            auto& turn = last && app.replacement ? *app.replacement : stored;
            PushID(index++);
            if (turn.user) {
                const float wrap = column*.84f-px(32);
                const ImVec2 measure = CalcTextSize(turn.text.c_str(),nullptr,false,wrap);
                const float bubble = std::min(column, measure.x+px(32));
                SetCursorPosX(inset+column-bubble);
                markdown(app,"user",turn.text,bubble,true);
            } else {
                if (!turn.reasoning.empty()) {
                    SetCursorPosX(inset-px(12));
                    PushFont(app.secondary,14);
                    PushStyleColor(ImGuiCol_Text,quiet);
                    PushStyleColor(ImGuiCol_ButtonHovered,surface);
                    if (control("##reasoning",turn.expanded ? Mark::down : Mark::right,size(130,30),"Reasoning"))
                        { turn.expanded = !turn.expanded; turn.disclosure_changed = true; }
                    PopStyleColor(2);
                    PopFont();
                    if (turn.expanded) {
                        SetCursorPosX(inset+px(14));
                        PushStyleColor(ImGuiCol_Text,quiet);
                        markdown(app,"reasoning",turn.reasoning,column-px(14));
                        PopStyleColor();
                        SetCursorPosX(inset+px(14));
                        if (control("##copy-reasoning",Mark::copy,size(27,24))) SetClipboardText(turn.reasoning.c_str());
                        hint("Copy reasoning");
                    }
                }
                SetCursorPosX(inset);
                markdown(app,"text",turn.text,column);
            }
            SetCursorPosX(turn.user ? inset+column-px(27) : inset);
            if (control("##copy",Mark::copy,size(27,24))) SetClipboardText(turn.text.c_str());
            hint("Copy message");
            if (!turn.user && last) {
                SameLine();
                BeginDisabled(app.busy());
                if (SmallButton("Regenerate")) app.send(true);
                EndDisabled();
            }
            if (turn.terminal) {
                const auto& e = *turn.terminal;
                if (e.statistics) {
                    const auto& stats = *e.statistics;
                    SameLine();
                    PushFont(app.secondary,13);
                    if (stats.generation_tokens_per_second > 0) {
                        TextDisabled("%.1f tok/s ·",stats.generation_tokens_per_second);
                        SameLine();
                    }
                    const bool completed_prefill=stats.first_token_seconds.has_value() || e.finish==lc::Finish::end_of_generation;
                    TextDisabled("%d / %d %s",(completed_prefill ? stats.prompt_tokens : stats.processed_tokens)+stats.completed_decode_steps,
                        stats.context_capacity,completed_prefill ? "context" : "evaluated");
                    if (IsItemHovered()) {
                        BeginTooltip();
                        Text("%d prompt tokens · %d sampled",stats.prompt_tokens,stats.generated_tokens);
                        if (completed_prefill && stats.processed_tokens<stats.prompt_tokens)
                            Text("%d reused · %d evaluated",stats.prompt_tokens-stats.processed_tokens,stats.processed_tokens);
                        const auto& cfg = stats.effective_sampling;
                        if (cfg.temperature) Text("Temperature %.4g",*cfg.temperature);
                        if (cfg.top_p) Text("Top P %.4g",*cfg.top_p);
                        if (cfg.top_k) Text("Top K %d",*cfg.top_k);
                        if (cfg.min_p) Text("Min P %.4g",*cfg.min_p);
                        if (cfg.repetition_penalty) Text("Repetition penalty %.4g",*cfg.repetition_penalty);
                        Text("Thinking requested: %s", !stats.requested_thinking ? "Model default" :
                            *stats.requested_thinking ? "Enabled" : "Disabled");
                        Text("Native input %s · reasoning parser %s",stats.enable_thinking ? "on" : "off",
                            stats.parser_supports_thinking ? "yes" : "no");
                        EndTooltip();
                    }
                    PopFont();
                }
                SetCursorPosX(inset);
                if (e.statistics && e.statistics->requested_thinking == false && !turn.reasoning.empty())
                    TextWrapped("The model returned reasoning with thinking disabled.");
                if (e.type == lc::EventType::cancelled) TextDisabled("Stopped");
                if (e.type == lc::EventType::interrupted) TextDisabled("Interrupted");
                if (e.type == lc::EventType::error) TextWrapped("Generation failed. %s",e.text.c_str());
                if (e.finish == lc::Finish::token_limit) {
                    PushTextWrapPos(inset+column);
                    TextUnformatted(turn.text.empty() && !turn.reasoning.empty() ?
                        "Maximum response tokens reached during reasoning, before an answer." :
                        "Maximum response tokens reached.");
                    PopTextWrapPos();
                } else if (turn.text.empty() && !turn.reasoning.empty() && e.type == lc::EventType::finished) {
                    TextWrapped("%s",e.finish == lc::Finish::stop_string ?
                        "Native stop string reached before an answer." : "Model ended generation before an answer.");
                }
                if (!e.output || !e.output->replayable) {
                    SetCursorPosX(inset); PushTextWrapPos(inset+column);
                    Text("Faithful continuation unavailable. %s Regenerate this reply to continue.",
                        e.output ? e.output->parse_error.c_str() : "No native history was returned.");
                    PopTextWrapPos();
                }
            }
            if ((!turn.attempt_text.empty() || !turn.attempt_reasoning.empty()) &&
                TreeNode("Interrupted attempt")) {
                if (!turn.attempt_reasoning.empty()) { TextDisabled("Reasoning"); markdown(app,"attempt_reasoning",turn.attempt_reasoning,column); }
                if (!turn.attempt_text.empty()) markdown(app,"attempt_text",turn.attempt_text,column);
                TreePop();
            }
            gap(12);
            PopID();
        }
    }
    for (auto* detail : {&app.storage_error,&app.status_detail,&t.notice}) if (!detail->empty()) {
        SetCursorPosX(inset); PushTextWrapPos(inset+column);
        TextUnformatted(detail->c_str()); PopTextWrapPos();
    }
    if ((follow || app.jump_to_latest) && !t.turns.empty()) SetScrollHereY(1);
    app.jump_to_latest=false;
    if (!follow && GetScrollMaxY()>px(2)) {
        auto bottom=GetWindowPos();
        SetCursorScreenPos({bottom.x+width-px(55),bottom.y+height-px(43)});
        if (control("##latest",Mark::latest,size(30,30),nullptr,surface)) app.jump_to_latest=true;
        hint("Return to latest message");
    }
    EndChild();
    PopID();
}

float composer(App& app, Thread& t, float left, float width, float bottom) {
    const float w = std::min(px(710), width-px(44));
    const float x = left+(width-w)/2;
    const float input_w = w-px(32);
    const auto measured = CalcTextSize(t.draft.c_str(),nullptr,false,input_w-px(18)-GetStyle().ScrollbarSize);
    const float text_h = measured.y + (t.draft.ends_with('\n') ? GetTextLineHeight() : 0);
    const float input_h = std::clamp(text_h,GetTextLineHeight(),GetTextLineHeight()*5)+px(15);
    const float h = input_h+px(56);
    const float y = bottom-h-px(22);
    at(x,y);
    const auto p = GetCursorScreenPos();
    const ImVec2 end{p.x+w,p.y+h};
    auto* d = GetWindowDrawList();
    d->AddRectFilled(p,end,surface,px(16));
    d->AddRect(p,end,edge,px(16));
    at(x+px(16),y+px(9));
    PushStyleColor(ImGuiCol_FrameBg,clear);
    PushStyleVar(ImGuiStyleVar_FramePadding,size(0,6));
    PushID(t.id);
    BeginDisabled(app.busy() || !app.storage_error.empty());
    bool enter = InputTextMultiline("##message",t.draft.data(),t.draft.capacity()+1,{input_w,input_h},
        ImGuiInputTextFlags_CallbackResize | ImGuiInputTextFlags_CtrlEnterForNewLine |
        ImGuiInputTextFlags_WordWrap | ImGuiInputTextFlags_EnterReturnsTrue,resize_string,&t.draft);
    if (IsItemEdited()) app.draft_changed();
    EndDisabled();
    if (t.draft.empty() && !IsItemActive())
        d->AddText({p.x+px(16),p.y+px(15)},quiet,"Write a message…");
    PopID();
    PopStyleVar();
    PopStyleColor();
    at(x+px(16),y+h-px(29));
    caption(app.secondary,"Shift + Enter for a new line");
    at(x+w-px(46),y+h-px(42));
    const bool generating = app.operation == Operation::generate;
    BeginDisabled(!generating && !app.can_send());
    PushStyleVar(ImGuiStyleVar_FrameRounding,px(16));
    bool clicked = control("##send",generating ? Mark::stop : Mark::send,size(32,32),nullptr,IM_COL32(83,84,85,255));
    PopStyleVar();
    EndDisabled();
    hint(generating ? "Stop generation" : "Send message");
    if (clicked && generating) app.stop();
    else if (clicked || enter) app.send();
    return y;
}

void dialogs(App& app, Dialog request) {
    constexpr const char* ids[] = {"","Settings###settings-dialog","Rename conversation","Delete conversation?"};
    if (request == Dialog::settings) {
        app.edit_settings = app.preferences;
        app.edit_timeout = app.idle_minutes;
        app.edit_restore = app.restore_model;
        app.settings_error.clear();
    }
    if (request != Dialog::none) OpenPopup(ids[static_cast<int>(request)]);
    for (auto which : {Dialog::settings,Dialog::rename,Dialog::erase}) {
        const char* id = ids[static_cast<int>(which)];
        SetNextWindowPos(GetMainViewport()->GetCenter(),ImGuiCond_Always,{.5f,.5f});
        SetNextWindowSize({px(414),0});
        if (!BeginPopupModal(id,nullptr,ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove |
            (which == Dialog::settings ? ImGuiWindowFlags_NoTitleBar : 0))) continue;
        if (which == Dialog::settings) settings(app);
        else {
            auto it = std::find_if(app.threads.begin(),app.threads.end(),[&](auto& t){return t.id == app.editing;});
            if (it != app.threads.end()) {
                bool enter = false;
                if (which == Dialog::rename) {
                    if (IsWindowAppearing()) SetKeyboardFocusHere();
                    SetNextItemWidth(-1);
                    enter = InputText("##name",app.name.data(),app.name.size(),ImGuiInputTextFlags_EnterReturnsTrue |
                        ImGuiInputTextFlags_AutoSelectAll);
                } else TextWrapped("Delete “%s” and its messages?",it->title.c_str());
                gap(4);
                if (Button("Cancel") || IsKeyPressed(ImGuiKey_Escape)) CloseCurrentPopup();
                SameLine();
                bool empty = which == Dialog::rename && app.name[0] == 0;
                BeginDisabled(empty || app.busy() || !app.storage_error.empty());
                if ((Button(which == Dialog::rename ? "Save" : "Delete") || enter) && !empty && !app.busy() && app.storage_error.empty()) {
                    if (which == Dialog::rename) { it->title = app.name.data(); app.save_thread(*it); }
                    else app.erase(it->id);
                    CloseCurrentPopup();
                    if (which == Dialog::rename && enter) SetNavCursorVisible(false);
                }
                EndDisabled();
            }
        }
        EndPopup();
    }
}
} // namespace

void App::draw() {
    using namespace ImGui;
    if (IsMouseClicked(0) || IsKeyPressed(ImGuiKey_Escape)) selection={};
    auto* view = GetMainViewport();
    SetNextWindowPos(view->Pos);
    SetNextWindowSize(view->Size);
    PushStyleVar(ImGuiStyleVar_WindowPadding,{0,0});
    PushStyleVar(ImGuiStyleVar_WindowRounding,0);
    PushStyleVar(ImGuiStyleVar_WindowBorderSize,0);
    Begin("##workspace",nullptr,ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
          ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoBringToFrontOnFocus);
    PopStyleVar(3);
    const auto [w,h] = view->Size;
    float left = 0;
    Dialog dialog_request = Dialog::none;
    if (sidebar) {
        const float max_width = std::max(174.f,std::min(360.f,w/px(1)-354.f));
        left = px(std::clamp(sidebar_width,174.f,max_width));
        const auto p = view->Pos;
        GetWindowDrawList()->AddRectFilled(p,{p.x+left,p.y+h},side);
        GetWindowDrawList()->AddLine({p.x+left-1,p.y},{p.x+left-1,p.y+h},edge);
        dialog_request = ui::sidebar(*this,left,h);
        at(left-px(4),0);
        InvisibleButton("##split",{px(8),h});
        if (IsItemHovered() || IsItemActive()) SetMouseCursor(ImGuiMouseCursor_ResizeEW);
        if (IsItemActive() && IsMouseDragging(ImGuiMouseButton_Left,0))
            sidebar_width = std::clamp((GetIO().MousePos.x-p.x)/px(1),174.f,max_width);
        if (IsItemDeactivated()) save_settings();
        // Keep the history child out of the splitter's right-hand hit area.
        left += px(4);
    }
    header(*this,left,w-left);
    float top = composer(*this,current(),left,w-left,h);
    messages(*this,current(),left,w-left,std::max(px(50),top-px(67)));
    if (selection.owner && selection.frame!=GetFrameCount()) selection={};
    dialogs(*this,dialog_request);
    End();
}
} // namespace ui
