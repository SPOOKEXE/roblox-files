#pragma once
#include <string>
#include <vector>

// `rbxl download-assets <place> <out_dir> [--force]`. Only built when CMake
// finds libcurl; see tools/rbxl-cli/CMakeLists.txt.
int cmdDownloadAssets(const std::vector<std::string>& args);
