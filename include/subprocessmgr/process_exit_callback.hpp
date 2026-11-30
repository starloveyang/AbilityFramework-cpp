#pragma once
#include <functional>
#include <uvw/process.h>
using ProcessExitCallback = std::function<void(const uvw::exit_event&)>;
