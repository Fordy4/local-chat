#include "interface.h"
#include <algorithm>
#include <cmath>
#include <type_traits>

namespace ui {
int resize_string(ImGuiInputTextCallbackData* data) {
    auto& s = *static_cast<std::string*>(data->UserData);
    s.resize(data->BufTextLen);
    data->Buf = s.data();
    return 0;
}
namespace {
using namespace ImGui;
float unit(float n) { return n*GetStyle().FontScaleDpi; }
void label(const char* name) {
    AlignTextToFramePadding();
    TextUnformatted(name);
    SameLine(unit(172));
    SetNextItemWidth(-1);
}
template<class T>
void override_field(const char* name, std::optional<T>& field, T initial) {
    PushID(name);
    label(name);
    bool enabled = field.has_value();
    if (Checkbox("##override",&enabled)) {
        if (enabled) field = initial;
        else field.reset();
    }
    SameLine();
    if (field) {
        SetNextItemWidth(-1);
        if constexpr (std::is_same_v<T,int>) InputInt("##value",&*field,0);
        else InputFloat("##value",&*field,0,0,"%.4g");
    } else TextDisabled("Automatic");
    PopID();
}
template<class E> void choice(const char* name, E& field, const char* items) {
    label(name);
    int index = static_cast<int>(field);
    PushID(name);
    if (Combo("##value",&index,items)) field = static_cast<E>(index);
    PopID();
}
}

void settings(App& a) {
    using namespace ImGui;
    auto& p = a.edit_settings;
    auto& s = p.sampling;
    auto& m = p.model;
    PushFont(nullptr,22);
    TextUnformatted("Settings");
    PopFont();
    for (bool advanced : {false,true}) {
        if (advanced) SameLine();
        PushStyleColor(ImGuiCol_Button,GetStyleColorVec4(advanced == a.advanced ? ImGuiCol_HeaderActive : ImGuiCol_Button));
        if (Button(advanced ? "Advanced" : "General")) a.advanced = advanced;
        PopStyleColor();
    }
    Separator();
    BeginChild("settings fields",{0,std::min(unit(400),GetMainViewport()->Size.y-unit(194))},0,ImGuiWindowFlags_NoBackground);
    if (a.advanced) {
        TextDisabled("Model and context · Apply reloads a resident model");
        label("Context (tokens)"); InputInt("##context",&m.context,0);
        override_field("GPU offload layers",m.gpu_layers,0);
        choice("Flash Attention",m.flash,"Automatic\0Enabled\0Disabled\0");
        choice("KV precision",m.cache,"F16\0Q8_0\0Q4_0\0");
        label("CPU threads"); InputInt("##threads",&m.threads,0);
        TextDisabled("Zero threads selects the native default.");
        if (a.resident) {
            const auto& i = *a.resident;
            Separator();
            TextWrapped("Active · %s · %d context · %d threads · %d/%d GPU layers",
                i.backend.c_str(),i.context,i.threads,i.gpu_layers,i.offloadable_layers);
            TextWrapped("Flash %s · K %s · V %s",i.flash ? "on" : "off",i.attention_k.c_str(),i.attention_v.c_str());
            if (!i.placement_note.empty()) TextWrapped("%s",i.placement_note.c_str());
        }
        Separator();
        constexpr int minutes[]{1,5,10,30,0};
        int index = static_cast<int>(std::find(std::begin(minutes),std::end(minutes),a.edit_timeout)-std::begin(minutes));
        choice("Unload after",index,"1 minute\0" "5 minutes\0" "10 minutes\0" "30 minutes\0Never\0");
        a.edit_timeout = minutes[index];
        Checkbox("Load last model at startup",&a.edit_restore);
    } else {
        TextDisabled("All models and chats · Next response");
        label("Max response (tokens)"); InputInt("##limit",&s.output_tokens,0);
        override_field("Temperature",s.temperature,0.8f);
        override_field("Top P",s.top_p,0.95f);
        override_field("Top K",s.top_k,40);
        override_field("Min P",s.min_p,0.05f);
        override_field("Repetition penalty",s.repetition_penalty,1.f);
        {
            int index = !p.thinking ? 0 : *p.thinking ? 1 : 2;
            choice("Thinking",index,"Model default\0Enabled\0Disabled\0");
            p.thinking = index ? std::optional<bool>(index == 1) : std::nullopt;
        }
        if (p.thinking && a.resident && !a.resident->thinking_control)
            TextWrapped("This template showed no change in the native thinking probe. Your preference is retained.");
        TextUnformatted("System prompt");
        InputTextMultiline("##system",p.system.data(),p.system.capacity()+1,{-1,unit(53)},
            ImGuiInputTextFlags_CallbackResize | ImGuiInputTextFlags_WordWrap,resize_string,&p.system);
    }
    EndChild();
    if (!a.settings_error.empty()) TextWrapped("%s",a.settings_error.c_str());
    if (Button("Restore defaults")) { p = {}; a.edit_timeout = 5; a.edit_restore = false; a.settings_error.clear(); }
    SameLine();
    if (Button("Cancel") || IsKeyPressed(ImGuiKey_Escape)) CloseCurrentPopup();
    SameLine();
    BeginDisabled(a.busy() || !a.storage_error.empty());
    if (Button("Apply")) {
        if (m.context < 64 || m.context > 262144 || m.threads < 0 || m.threads > 256 ||
            (m.gpu_layers && (*m.gpu_layers < 0 || *m.gpu_layers > 2048)))
            a.settings_error = "Use 64–262144 context, 0–256 threads and 0–2048 GPU layers.";
        else if (m.cache != lc::Cache::f16 && m.flash == lc::Flash::disabled)
            a.settings_error = "Quantized KV requires Flash Attention.";
        else if (s.output_tokens < 1 || s.output_tokens > 262144 ||
            (s.top_p && !(*s.top_p >= 0 && *s.top_p <= 1)) ||
            (s.min_p && !(*s.min_p >= 0 && *s.min_p <= 1)) ||
            (s.temperature && !std::isfinite(*s.temperature)) ||
            (s.repetition_penalty && !(*s.repetition_penalty > 0 && std::isfinite(*s.repetition_penalty))))
            a.settings_error = "Check the response limit, probabilities and repetition penalty.";
        else {
            bool reload = a.resident && !can_reuse(*a.resident,m);
            a.preferences = p;
            a.idle_minutes = a.edit_timeout;
            a.restore_model = a.edit_restore;
            a.save_settings();
            a.reset_timer();
            if (reload) a.load();
            CloseCurrentPopup();
        }
    }
    EndDisabled();
}
} // namespace ui
