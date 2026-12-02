#include "cluster.h"
#include <windows.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

using fatfish::Cluster;
using fatfish::Json;
namespace fs = std::filesystem;

void require(bool yes, const char* message) {
    if (!yes) throw std::runtime_error(message);
}

void write(const fs::path& path, const Json& value) {
    std::ofstream out(path, std::ios::binary);
    out << value.dump(2);
    if (!out) throw std::runtime_error("unable to write the test state");
}

Json pool(const char* id, const char* provider, const char* model, const char* name, bool enabled) {
    return {{"id", id}, {"provider", provider}, {"model", model}, {"name", name}, {"enabled", enabled},
        {"concurrency", 1}, {"effort", ""}, {"efforts", Json::array()}, {"defaultEffort", ""}};
}

int main() {
    const auto folder = fs::temp_directory_path() / ("fatfish-pools-" + fatfish::id());
    fs::create_directories(folder);
    _wputenv_s(L"FATFISHBOX_DATA_DIR", folder.c_str());
    _wputenv_s(L"FATFISHBOX_LEGACY_STATE_DIR", (folder / L"legacy").c_str());
    int status = 0;
    try {
        Json settings{{"revision", 0}, {"configPath", ""}, {"authPath", ""}, {"permission", "danger-full-access"},
            {"preset", "ptc"},
            {"accounts", Json{{"alpha", {{"id", "alpha"}, {"name", "账号甲"}}},
                              {"beta", {{"id", "beta"}, {"name", "账号乙"}}}}},
            {"pools", Json{{"p1", pool("p1", "alpha", "m1", "模型甲", true)},
                           {"p2", pool("p2", "beta", "m2", "模型乙", false)}}},
            {"modelCatalog", Json{{"alpha", Json::array({"m1"})}, {"beta", Json::array({"m2", "m3"})}}}};
        write(folder / "state.json", Json{{"settings", settings}, {"sessions", Json::object()}});
        Cluster cluster(folder);

        auto appearance = cluster.invoke("cluster_desktop_appearance");
        require(appearance.value("theme", "") == "system" && appearance.value("backdrop", "") == "mica",
            "the default appearance is system theme with mica");
        appearance = cluster.invoke("cluster_desktop_appearance", {{"theme", "light"}, {"backdrop", "acrylic"}});
        require(appearance.at("theme") == "light" && appearance.at("backdrop") == "acrylic",
            "the appearance stores the requested theme and material");
        require(cluster.invoke("cluster_desktop_appearance").at("theme") == "light",
            "the appearance survives a new database read");
        bool rejected = false;
        try { cluster.invoke("cluster_desktop_appearance", {{"backdrop", "blur"}}); }
        catch (const std::exception&) { rejected = true; }
        require(rejected, "an unknown window material is rejected");

        auto added = cluster.invoke("cluster_desktop_pools",
            {{"action", "add_pool"}, {"accountId", "alpha"}, {"model", "m9"}, {"name", "模型九"}});
        require(added.at("changed") == true && added.at("settings").at("pools").size() == 3,
            "adding a model grows the pool list");
        const auto new_id = added.at("poolId").get<std::string>();
        rejected = false;
        try {
            cluster.invoke("cluster_desktop_pools", {{"action", "add_pool"}, {"accountId", "alpha"}, {"model", "m9"}});
        } catch (const std::exception&) { rejected = true; }
        require(rejected, "a duplicate model in the same account is rejected");

        auto renamed = cluster.invoke("cluster_desktop_pools",
            {{"action", "rename_account"}, {"accountId", "alpha"}, {"name", "账号甲（改名）"}});
        require(renamed.at("settings").at("accounts").at("alpha").at("name") == "账号甲（改名）",
            "the account name is editable");
        renamed = cluster.invoke("cluster_desktop_pools",
            {{"action", "rename_pool"}, {"poolId", new_id}, {"name", "模型九（改名）"}});
        require(renamed.at("settings").at("pools").at(new_id).at("name") == "模型九（改名）",
            "the model name is editable");

        auto pruned = cluster.invoke("cluster_desktop_pools", {{"action", "prune_missing"}});
        require(pruned.at("removed") == 1 && !pruned.at("settings").at("pools").contains(new_id),
            "the prune removes a model that the imported catalog no longer lists");
        require(pruned.at("settings").at("pools").contains("p1"),
            "the prune keeps a model that the catalog still lists");

        auto deleted = cluster.invoke("cluster_desktop_pools", {{"action", "delete_pool"}, {"poolId", "p1"}});
        require(!deleted.at("settings").at("pools").contains("p1"), "a model can be deleted");
        deleted = cluster.invoke("cluster_desktop_pools", {{"action", "delete_account"}, {"accountId", "beta"}});
        require(!deleted.at("settings").at("accounts").contains("beta") &&
                !deleted.at("settings").at("pools").contains("p2"),
            "deleting an account removes its models");

        auto cleared = cluster.invoke("cluster_desktop_pools", {{"action", "clear"}});
        require(cleared.at("settings").at("accounts").empty() && cleared.at("settings").at("pools").empty(),
            "the clear action removes every account and model");
    } catch (const std::exception& error) {
        std::cerr << error.what() << std::endl;
        status = 1;
    }
    fs::remove_all(folder);
    if (!status) std::cout << "Account and model pool administration passed." << std::endl;
    return status;
}
