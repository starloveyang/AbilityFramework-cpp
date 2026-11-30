#pragma once

#include <cxxopts.hpp>
#include <string>

struct ProgramOptions {
    bool show_help = false;
    bool dump_default = false;
    bool show_version = false;

    std::string help_info;
    std::string default_config;
    std::string version_info;
    std::string config_file;
    std::string output_file;
    int verbose_log = 0;
};

ProgramOptions parse_arguments(int argc, const char* argv[]);
