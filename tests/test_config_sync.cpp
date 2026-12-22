/**
 * Config sync test: engine_config.json "world_objects" and
 * config/world_objects.json must stay in sync (same types, model paths and
 * scale bounds) so the two config sources cannot drift apart.
 */
#include <gtest/gtest.h>
#include <json/json.h>
#include <fstream>
#include <string>

namespace {

bool LoadJson(const char* path, Json::Value& out) {
    std::ifstream in(path);
    if (!in.is_open()) return false;
    Json::CharReaderBuilder builder;
    std::string errors;
    return Json::parseFromStream(builder, in, &out, &errors) && out.isObject();
}

} // namespace

TEST(ConfigSyncTest, WorldObjectsMatchBetweenConfigSources) {
    Json::Value engine, world;
    ASSERT_TRUE(LoadJson("engine_config.json", engine)) << "read engine_config.json";
    ASSERT_TRUE(LoadJson("config/world_objects.json", world)) << "read config/world_objects.json";

    const Json::Value& a = engine["world_objects"];
    const Json::Value& b = world["world_objects"];
    ASSERT_TRUE(a.isArray());
    ASSERT_TRUE(b.isArray());
    ASSERT_FALSE(a.empty()) << "engine_config.json world_objects is empty";
    ASSERT_EQ(a.size(), b.size());

    for (Json::ArrayIndex i = 0; i < a.size(); ++i) {
        EXPECT_EQ(a[i]["type"].asString(), b[i]["type"].asString()) << "entry " << i;
        EXPECT_EQ(a[i]["modelPath"].asString(), b[i]["modelPath"].asString()) << "entry " << i;
        EXPECT_FLOAT_EQ(a[i]["minScale"].asFloat(), b[i]["minScale"].asFloat()) << "entry " << i;
        EXPECT_FLOAT_EQ(a[i]["maxScale"].asFloat(), b[i]["maxScale"].asFloat()) << "entry " << i;
        EXPECT_FLOAT_EQ(a[i]["windSway"].asFloat(), b[i]["windSway"].asFloat()) << "entry " << i;
    }
}
