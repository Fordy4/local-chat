#include "../app/interface.h"
#include "../app/code-highlight.h"
#include <iostream>
#include <stdexcept>

namespace {
void check(bool ok,const char* message) { if (!ok) throw std::runtime_error(message); }

void render(ui::App& app,std::string_view source,std::string_view expected,bool select=true) {
    ImGui::NewFrame();
    ImGui::SetNextWindowSize({650,650});
    ImGui::Begin("Test");
    if (select) {
        ImGui::PushID("answer");
        app.selection={ImGui::GetID("text"),0,expected.size(),{}};
        ImGui::PopID();
    }
    ui::markdown(app,"answer",source,520);
    ImGui::End();
    ImGui::Render();
    check(app.selection.prefix==expected,"Readable selection differs");
}
void lexical_checks() {
    using namespace ui::syntax;
    for (auto name:{"python","cpp","ts","json","bash"}) {
        Lexer lex{language(name)};
        std::string_view input="true 21 \"value\"";
        std::string collected;
        bool keyword=false,number=false,string=false;
        lex.line(input,[&](View part,Token t){
            collected+=part; keyword|=t==Token::keyword; number|=t==Token::number; string|=t==Token::string;
        });
        check(collected==input && keyword && number && string,"lexical categories");
    }
    Lexer cpp{Language::c};
    cpp.line("/* début",[](View,Token t){check(t==Token::comment,"open comment");});
    cpp.line("end */",[](View,Token t){check(t==Token::comment,"close comment");});
    check(!cpp.block_comment,"comment state");
    Lexer unknown{language("unrecognized")};
    unknown.line("**λ** # 2",[](View s,Token t){check(s=="**λ** # 2" && t==Token::plain,"unknown language");});
}
}
int main() {
    try {
        lexical_checks();
        ImGui::CreateContext();
        auto& io=ImGui::GetIO();
        io.IniFilename=io.LogFilename=nullptr;
        io.DisplaySize={800,800};
        unsigned char* pixels; int width,height;
        io.Fonts->GetTexDataAsRGBA32(&pixels,&width,&height);
        ui::App app;
        app.mono=app.bold=app.italic=io.Fonts->Fonts.front();
        // Prime the size entry before installing the test selection, just as a visible frame precedes a click.
        auto inspect=[&](std::string_view source,std::string_view expected) {
            app.selection={};
            render(app,source,{},false); render(app,source,expected);
        };
        ui::Turn turn;
        turn.apply_channel({ui::lc::EventType::answer,1,"**Count**\n~~~python\n    n = 12"});
        inspect(turn.text,"Count\n    n = 12");
        turn.apply_channel({ui::lc::EventType::answer,1,"\n~~~\n"});
        render(app,turn.text,"Count\n    n = 12",false);
        ui::lc::Event replacement{ui::lc::EventType::answer,1,"Replaced 🙂"};
        replacement.replace_text=true; turn.apply_channel(std::move(replacement));
        render(app,turn.text,{},false);
        check(!app.selection.owner && turn.text=="Replaced 🙂","replacement kept stale selection");
        inspect("| Name | Value |\n| :-","| Name | Value |\n| :-");
        const std::string table="| **Name** | Value |\n| :--- | ---: |\n| `a|b` | x\\|y |\nshort | bad | row";
        inspect(table,"Name\tValue\na|b\tx|y\nshort | bad | row");
        inspect("literal | punctuation","literal | punctuation");
        inspect("~~~\n# | **literal**\n~~~","# | **literal**\n");
        render(app,{}, {},false);
        check(!app.selection.owner,"empty replacement kept selection");
        ImGui::DestroyContext();
        std::cout<<"Styled selections, lexical categories, open and completed fences, incomplete and malformed tables, "
                    "literal pipes and replacement-to-empty passed.\n";
        return 0;
    } catch(const std::exception& e) { std::cerr<<e.what()<<'\n'; return 1; }
}
