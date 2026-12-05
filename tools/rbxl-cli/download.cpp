// `rbxl download-assets`: fetches the meshes a place's parts draw and saves
// Roblox's raw responses under their asset ids in one folder:
//
// - each MeshPart or SpecialMesh mesh as `<asset id>.mesh`, a Roblox mesh file
//   (`version 1.00` to `version 5.00` and later);
// - the baked mesh behind every union as `<asset id>.rbxm`;
// - each image a surface draws (a MeshPart's texture, every SurfaceAppearance
//   map, a SpecialMesh's texture, a Decal's or Texture's image) as
//   `<asset id>.png` or `.jpg`, by what Roblox sent.
//
// Beside each one it writes `<asset id>.physics`: that union's
// PhysicalConfigData bytes from the place. A union in another place that has
// lost its AssetId still carries identical bytes, so an importer can find its
// mesh by comparing them.
//
// Each saved file is a PartOperationAsset model whose MeshData property holds
// the union's CSGMDL mesh (obfuscated in versions 2 and 4). Nothing here
// decodes it; the files are left exactly as Roblox served them so they can be
// processed however the caller likes.
//
// Roblox's asset delivery refuses most requests without a signed-in session,
// so the `.ROBLOSECURITY` cookie is read from the ROBLOSECURITY environment
// variable. It is only ever sent to assetdelivery.roblox.com, never to the
// download location that endpoint answers with, and it is never printed.
#include "download.hpp"

#include <rbxl/rbxl.hpp>

#include <curl/curl.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace {

struct Response {
    long status = 0;
    std::string body;
    std::string error;  // transport failure; empty when the request completed
};

size_t appendBody(char* data, size_t size, size_t count, void* out) {
    static_cast<std::string*>(out)->append(data, size * count);
    return size * count;
}

// One GET. `cookie` is attached only when non-empty.
Response get(const std::string& url, const std::string& cookie) {
    Response r;
    CURL* curl = curl_easy_init();
    if (!curl) { r.error = "curl_easy_init failed"; return r; }
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, "");  // gzip handled by curl
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "Roblox/WinInet");
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 60L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, appendBody);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &r.body);
    std::string cookieHeader;
    if (!cookie.empty()) {
        cookieHeader = ".ROBLOSECURITY=" + cookie;
        curl_easy_setopt(curl, CURLOPT_COOKIE, cookieHeader.c_str());
    }
    const CURLcode code = curl_easy_perform(curl);
    if (code != CURLE_OK) r.error = curl_easy_strerror(code);
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &r.status);
    curl_easy_cleanup(curl);
    return r;
}

// The JSON string value after `"key":` in `json`, with the escapes Roblox
// uses in URLs undone. Enough for assetdelivery's flat responses; not a
// general JSON reader.
std::optional<std::string> jsonString(const std::string& json, const std::string& key) {
    const std::string marker = "\"" + key + "\":\"";
    const auto at = json.find(marker);
    if (at == std::string::npos) return std::nullopt;
    std::string out;
    for (std::size_t i = at + marker.size(); i < json.size(); ++i) {
        const char c = json[i];
        if (c == '"') return out;
        if (c != '\\' || i + 1 >= json.size()) { out += c; continue; }
        const char e = json[++i];
        if (e == 'u' && i + 4 < json.size()) {
            const unsigned long code = std::strtoul(json.substr(i + 1, 4).c_str(), nullptr, 16);
            if (code < 0x80) out += static_cast<char>(code);
            i += 4;
        } else if (e == 'n') out += '\n';
        else if (e == 't') out += '\t';
        else out += e;  // \" \\ \/
    }
    return std::nullopt;
}

// GET with a few retries when Roblox rate-limits (429) or has a server error.
Response getWithRetry(const std::string& url, const std::string& cookie) {
    Response r;
    for (int attempt = 0; attempt < 4; ++attempt) {
        r = get(url, cookie);
        if (r.error.empty() && r.status != 429 && r.status < 500) return r;
        std::this_thread::sleep_for(std::chrono::seconds(2 << attempt));
    }
    return r;
}

// Fetches one asset's bytes. Returns an empty string on success, else why it
// failed.
std::string fetchAsset(uint64_t id, const std::string& cookie, std::string& body) {
    const std::string api = "https://assetdelivery.roblox.com/v2/assetId/" + std::to_string(id);
    const Response meta = getWithRetry(api, cookie);
    if (!meta.error.empty()) return meta.error;
    const auto location = jsonString(meta.body, "location");
    if (meta.status != 200 || !location) {
        const auto message = jsonString(meta.body, "message");
        return "HTTP " + std::to_string(meta.status) + (message ? ": " + *message : std::string());
    }
    // The location is a signed CDN URL; the cookie is not sent there.
    Response asset = getWithRetry(*location, "");
    if (!asset.error.empty()) return asset.error;
    if (asset.status != 200) return "CDN HTTP " + std::to_string(asset.status);
    body = std::move(asset.body);
    return {};
}

// Writes `bytes` to `path`, beside it first and then renamed, so an
// interrupted run never leaves a truncated file that a later run would skip
// as already present. Returns an empty string on success, else why it failed.
std::string writeAtomically(const std::filesystem::path& path, const std::string& bytes) {
    const std::filesystem::path partial = path.string() + ".part";
    {
        std::ofstream out(partial, std::ios::binary);
        out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        if (!out) return "cannot write " + partial.string();
    }
    std::error_code ec;
    std::filesystem::rename(partial, path, ec);
    if (ec) return "cannot rename " + partial.string() + ": " + ec.message();
    return {};
}

// The extension an image is saved under, from its first bytes: Roblox serves
// PNG and JPEG; anything else is kept as `.image` for the caller to inspect.
const char* imageExtension(const std::string& bytes) {
    if (bytes.size() >= 8 && bytes.compare(0, 8, "\x89PNG\r\n\x1a\n") == 0) return ".png";
    if (bytes.size() >= 3 && static_cast<unsigned char>(bytes[0]) == 0xFF &&
        static_cast<unsigned char>(bytes[1]) == 0xD8 && static_cast<unsigned char>(bytes[2]) == 0xFF)
        return ".jpg";
    return ".image";
}

}  // namespace

int cmdDownloadAssets(const std::vector<std::string>& args) {
    if (args.size() < 4) {
        std::cerr << "usage: rbxl download-assets <place> <out_dir> [--force]\n";
        return 1;
    }
    const std::string& place = args[2];
    const std::filesystem::path outDir = args[3];
    bool force = false;
    for (std::size_t i = 4; i < args.size(); ++i) {
        if (args[i] == "--force") force = true;
        else { std::cerr << "error: unknown option " << args[i] << "\n"; return 1; }
    }

    auto loaded = rbxl::loadFile(place);
    if (!loaded) { std::cerr << "error: " << loaded.error().toString() << "\n"; return 1; }
    const rbxl::UnionAssetIds unions = rbxl::unionAssetIds(loaded.value());
    const std::vector<uint64_t> meshes = rbxl::meshAssetIds(loaded.value());
    const std::vector<uint64_t> textures = rbxl::textureAssetIds(loaded.value());
    std::cout << unions.ids.size() << " union asset(s), " << meshes.size() << " mesh asset(s) and "
              << textures.size() << " image asset(s) referenced";
    if (unions.unionsWithoutId)
        std::cout << "; " << unions.unionsWithoutId << " union(s) have no AssetId and are skipped";
    std::cout << "\n";
    if (unions.ids.empty() && meshes.empty() && textures.empty()) return 0;

    const char* env = std::getenv("ROBLOSECURITY");
    const std::string cookie = env ? env : "";
    if (cookie.empty())
        std::cerr << "warning: ROBLOSECURITY is not set; Roblox refuses most asset downloads without it\n";

    std::error_code ec;
    std::filesystem::create_directories(outDir, ec);
    if (ec) { std::cerr << "error: cannot create " << outDir << ": " << ec.message() << "\n"; return 1; }

    for (const auto& [id, bytes] : unions.physics) {
        const auto path = outDir / (std::to_string(id) + ".physics");
        if (!force && std::filesystem::exists(path)) continue;
        std::ofstream out(path, std::ios::binary);
        out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        if (!out) std::cerr << "failed to write " << path.string() << "\n";
    }

    // Unions as `.rbxm`, part meshes as `.mesh` and images by their format:
    // what Roblox serves for each. An empty extension means "decide from the
    // bytes", for images.
    std::vector<std::pair<uint64_t, std::string>> wanted;
    for (uint64_t id : unions.ids) wanted.emplace_back(id, ".rbxm");
    for (uint64_t id : meshes) wanted.emplace_back(id, ".mesh");
    for (uint64_t id : textures) wanted.emplace_back(id, "");

    curl_global_init(CURL_GLOBAL_DEFAULT);
    std::size_t saved = 0, skipped = 0, failed = 0;
    for (const auto& [id, extension] : wanted) {
        const std::string stem = std::to_string(id);
        bool present = false;
        for (const char* known : {".rbxm", ".mesh", ".png", ".jpg", ".image"}) {
            if ((extension.empty() || extension == known) && std::filesystem::exists(outDir / (stem + known)))
                present = true;
        }
        if (!force && present) { ++skipped; continue; }
        std::string body;
        std::string failure = fetchAsset(id, cookie, body);
        std::filesystem::path path = outDir / (stem + (extension.empty() ? imageExtension(body) : extension));
        if (failure.empty()) failure = writeAtomically(path, body);
        if (failure.empty()) {
            ++saved;
            std::cout << "saved " << path.string() << "\n";
        } else {
            ++failed;
            std::cerr << "failed " << id << ": " << failure << "\n";
        }
        // Stay well under Roblox's rate limit.
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
    }
    curl_global_cleanup();

    std::cout << saved << " saved, " << skipped << " already present, " << failed << " failed\n";
    return failed == 0 ? 0 : 1;
}
