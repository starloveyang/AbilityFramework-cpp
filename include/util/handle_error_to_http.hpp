#pragma once
#include <httplib.h>

void handle_error_to_http(
    const httplib::Request& req, httplib::Response& res, std::exception_ptr ex
) noexcept;
