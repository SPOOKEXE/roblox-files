#pragma once
#include <string>
#include <vector>

// `rbxl download-unions <place> <out_dir> [--force]`. Only built when CMake
// finds libcurl; see tools/rbxl-cli/CMakeLists.txt.
int cmdDownloadUnions(const std::vector<std::string>& args);
