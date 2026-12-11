#include "log.h"

// The upstream macros check the threshold before evaluating diagnostic arguments.
// No sink, worker or persistent transcript is installed by the text-chat adapter.
int common_log_get_verbosity_thold() { return -1; }
common_log * common_log_main() { return nullptr; }
void common_log_add(common_log *, ggml_log_level, const char *, ...) {}
