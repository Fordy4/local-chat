#pragma once
#include <string>
#include <string_view>

struct llama_model;
void check_template(const llama_model * model);
std::string render_prompt(const llama_model * model, std::string_view request, bool thinking);

