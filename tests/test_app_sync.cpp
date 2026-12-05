// AppSyncService::parseApps: what a Fire TV's appsV2 answer becomes in the
// device's app list (Home Assistant's "<name> App" select).
#include <gtest/gtest.h>

#include "services/AppSyncService.h"

#include <json/json.h>

using hms_firetv::AppSyncService;

namespace {

Json::Value entry(const std::string& id, const std::string& name, bool installed = true,
                  bool shortcut = false) {
    Json::Value v;
    v["appId"]         = id;
    v["name"]          = name;
    v["isInstalled"]   = installed;
    v["isShortcutApp"] = shortcut;
    return v;
}

std::vector<std::string> names(const std::vector<hms_firetv::DeviceApp>& apps) {
    std::vector<std::string> out;
    for (const auto& a : apps) out.push_back(a.app_name);
    return out;
}

}  // namespace

TEST(AppSync, InstalledAppsAreListedAndLauncherTilesAreNot) {
    Json::Value list(Json::arrayValue);
    list.append(entry("com.netflix.ninja", "Netflix"));
    list.append(entry("com.example.tile", "A Tile", true, /*shortcut=*/true));
    list.append(entry("com.example.gone", "Gone", /*installed=*/false));
    const auto apps = AppSyncService::parseApps("lr", list);
    EXPECT_EQ(names(apps), std::vector<std::string>{"Netflix"});
}

// Issue #1: every app was listed except Prime Video. Fire OS lists its own
// Prime Video as a launcher tile or as not installed; it launches by package.
TEST(AppSync, PrimeVideoIsListedHoweverTheFireTvFlagsIt) {
    for (const auto& prime : {entry("com.amazon.avod", "Prime Video", true, true),
                              entry("com.amazon.avod", "Prime Video", false, false),
                              entry("com.amazon.avod.thirdpartyclient", "Prime Video", false, true),
                              entry("com.amazon.firebat", "Prime Video", true, true)}) {
        Json::Value list(Json::arrayValue);
        list.append(entry("com.netflix.ninja", "Netflix"));
        list.append(prime);
        const auto apps = AppSyncService::parseApps("lr", list);
        ASSERT_EQ(apps.size(), 2u) << prime.toStyledString();
        EXPECT_EQ(apps[1].app_name, "Prime Video");
        EXPECT_EQ(apps[1].package_name, AppSyncService::kPrimeVideoPackage);
    }
}

TEST(AppSync, PrimeVideoListedTwiceIsOneEntry) {
    Json::Value list(Json::arrayValue);
    list.append(entry("com.amazon.avod", "Prime Video", true, true));
    list.append(entry("com.amazon.avod", "Prime Video"));
    const auto apps = AppSyncService::parseApps("lr", list);
    EXPECT_EQ(names(apps), std::vector<std::string>{"Prime Video"});
}
