#pragma once
#include "host_setup_model.h"
#include <atomic>
#include <functional>

namespace remoe::host_setup {
using Run = std::function<int(const Preferences&, const std::function<void()>&)>;
int show(const Run& manual, std::atomic_bool& running);
}
