#include "content.h"

#include <filesystem>
#include <fstream>

#include "footsteps.h"
#include "log.h"
#include "nlohmann/json.hpp"
#include "texture.h"

namespace pl::content {
namespace fs = std::filesystem;

void LoadMod(const std::string& modName, const std::wstring& modDir) {
    const fs::path dir(modDir);
    std::ifstream f(dir / "content.json");
    nlohmann::ordered_json j = nlohmann::ordered_json::parse(f, nullptr, false, true);  // comments allowed
    if (j.is_discarded() || !j.is_object() || !j.contains("Changes") || !j["Changes"].is_array()) {
        Log("  %s: content.json is not valid (needs a \"Changes\" list) - skipped", modName.c_str());
        return;
    }
    int ok = 0, total = 0;
    for (const auto& c : j["Changes"]) {
        ++total;
        // A wrong value type in content.json (text where a list is expected, ...) must never crash the
        // game: the change is skipped and the reason logged.
        try {
        if (!c.is_object() || !c.value("Enabled", true)) continue;
        const std::string action = c.value("Action", "");
        if (action == "ReplaceTexture") {
            const std::string target = c.value("Target", ""), file = c.value("FromFile", "");
            if (target.empty() || file.empty()) {
                Log("  %s: ReplaceTexture needs \"Target\" and \"FromFile\" (change %d)", modName.c_str(), total);
                continue;
            }
            const fs::path png = dir / fs::path(std::u8string(file.begin(), file.end()));
            if (texture::Replace(target, png.wstring(), modName)) ++ok;
        } else if (action == "Footsteps") {
            if (footsteps::Register(modName, modDir, c)) ++ok;
        } else {
            Log("  %s: unknown Action \"%s\" in content.json (change %d) - skipped", modName.c_str(), action.c_str(), total);
        }
        } catch (const std::exception& e) {
            Log("  %s: ERROR in content.json change %d: %s - skipped", modName.c_str(), total, e.what());
        }
    }
    Log("  %s: content %d of %d changes registered", modName.c_str(), ok, total);
}
}  // namespace pl::content
