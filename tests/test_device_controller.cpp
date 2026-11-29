#include <gtest/gtest.h>
#include "api/DeviceController.h"
#include "repositories/DeviceRepository.h"
#include "database/SQLiteDatabase.h"
#include <memory>
#include <string>
#include <vector>
#include <drogon/drogon.h>

using namespace hms_firetv;
using namespace drogon;

class DeviceControllerTest : public ::testing::Test {
protected:
    std::shared_ptr<SQLiteDatabase> db;
    void SetUp() override {
        // An in-memory SQLite database per test, wired into the repositories.
        //
        // These tests used to call DatabaseService::initialize() and nothing
        // else, which left DeviceRepository::db_ null - every repository call
        // then short-circuited to nullopt before touching a database, so the
        // controllers answered 500 and the assertions failed. They also fell
        // back to the PRODUCTION database and ran DELETEs against it. An
        // in-memory database fixes both: the repositories are actually wired,
        // and no test can reach real data.
        db = std::make_shared<SQLiteDatabase>(":memory:");
        db->connect();
        DeviceRepository::setDatabase(db);
    }

    void TearDown() override {
        // Cleanup test devices
        // Nothing to clean up - the in-memory database dies with the test.
        // The discovery removal is static; never leave one pointing into a
        // finished test.
        DeviceController::setDiscoveryRemove(nullptr);
    }
};

// Test: List devices endpoint
TEST_F(DeviceControllerTest, ListDevicesReturnsValidResponse) {
    DeviceController controller;

    bool callback_called = false;
    Json::Value response_data;

    auto req = HttpRequest::newHttpRequest();

    controller.listDevices(req, [&](const HttpResponsePtr& resp) {
        callback_called = true;
        std::string body(resp->getBody());
        Json::Reader reader;
        reader.parse(body, response_data);
    });

    EXPECT_TRUE(callback_called);
    EXPECT_TRUE(response_data.isMember("success"));
    EXPECT_TRUE(response_data["success"].asBool());
    EXPECT_TRUE(response_data.isMember("count"));
    EXPECT_TRUE(response_data.isMember("devices"));
    EXPECT_TRUE(response_data["devices"].isArray());
}

// The client token is a credential: it must never leave the service over
// HTTP. is_paired is what callers (the HA REST sensor, the web UI) need.
TEST_F(DeviceControllerTest, DeviceJsonNeverCarriesTheClientToken) {
    Device device;
    device.device_id = "token_hidden";
    device.name = "Token Hidden";
    device.ip_address = "192.0.2.20";
    ASSERT_TRUE(DeviceRepository::getInstance().createDevice(device).has_value());
    ASSERT_TRUE(db->completePairing("token_hidden", "secret-token-value"));

    DeviceController controller;
    std::string list_body, get_body;
    controller.listDevices(HttpRequest::newHttpRequest(),
                           [&](const HttpResponsePtr& resp) { list_body = std::string(resp->getBody()); });
    controller.getDeviceById(HttpRequest::newHttpRequest(),
                             [&](const HttpResponsePtr& resp) { get_body = std::string(resp->getBody()); },
                             "token_hidden");

    for (const std::string* body : {&list_body, &get_body}) {
        EXPECT_EQ(body->find("secret-token-value"), std::string::npos) << *body;
        EXPECT_EQ(body->find("\"client_token\""), std::string::npos) << *body;
        EXPECT_NE(body->find("\"is_paired\":true"), std::string::npos) << *body;
    }

    auto stored = DeviceRepository::getInstance().getDeviceById("token_hidden");
    ASSERT_TRUE(stored.has_value());
    Json::Value model_json = stored->toJson();
    EXPECT_FALSE(model_json.isMember("client_token"));
    EXPECT_TRUE(model_json["is_paired"].asBool());
}

// Test: Create device
TEST_F(DeviceControllerTest, CreateDeviceSuccess) {
    DeviceController controller;

    Json::Value device_data;
    device_data["device_id"] = "unittest_device_1";
    device_data["name"] = "Unit Test Device";
    device_data["ip_address"] = "192.168.1.100";
    device_data["api_key"] = "test_key";

    bool callback_called = false;
    Json::Value response_data;
    HttpStatusCode status_code;

    auto req = HttpRequest::newHttpJsonRequest(device_data);

    controller.createDevice(req, [&](const HttpResponsePtr& resp) {
        callback_called = true;
        status_code = resp->getStatusCode();
        std::string body(resp->getBody());
        Json::Reader reader;
        reader.parse(body, response_data);
    });

    EXPECT_TRUE(callback_called);
    EXPECT_EQ(status_code, k201Created);
    EXPECT_TRUE(response_data["success"].asBool());
    EXPECT_EQ(response_data["device"]["device_id"].asString(), "unittest_device_1");
}

// Test: Get device by ID
TEST_F(DeviceControllerTest, GetDeviceByIdSuccess) {
    // First create a device
    Device device;
    device.device_id = "unittest_device_2";
    device.name = "Test Device 2";
    device.ip_address = "192.168.1.101";
    device.api_key = "test_key";
    device.status = "offline";

    auto created = DeviceRepository::getInstance().createDevice(device);
    ASSERT_TRUE(created.has_value());

    // Now get it via controller
    DeviceController controller;

    bool callback_called = false;
    Json::Value response_data;

    auto req = HttpRequest::newHttpRequest();

    controller.getDeviceById(req, [&](const HttpResponsePtr& resp) {
        callback_called = true;
        std::string body(resp->getBody());
        Json::Reader reader;
        reader.parse(body, response_data);
    }, "unittest_device_2");

    EXPECT_TRUE(callback_called);
    EXPECT_TRUE(response_data["success"].asBool());
    EXPECT_EQ(response_data["device"]["device_id"].asString(), "unittest_device_2");
}

// Test: Update device
TEST_F(DeviceControllerTest, UpdateDeviceSuccess) {
    // Create device first
    Device device;
    device.device_id = "unittest_device_3";
    device.name = "Test Device 3";
    device.ip_address = "192.168.1.102";
    device.api_key = "test_key";
    device.status = "offline";

    DeviceRepository::getInstance().createDevice(device);

    // Update it
    DeviceController controller;

    Json::Value update_data;
    update_data["name"] = "Updated Test Device 3";
    update_data["status"] = "online";

    bool callback_called = false;
    Json::Value response_data;

    auto req = HttpRequest::newHttpJsonRequest(update_data);

    controller.updateDevice(req, [&](const HttpResponsePtr& resp) {
        callback_called = true;
        std::string body(resp->getBody());
        Json::Reader reader;
        reader.parse(body, response_data);
    }, "unittest_device_3");

    EXPECT_TRUE(callback_called);
    EXPECT_TRUE(response_data["success"].asBool());
    EXPECT_EQ(response_data["device"]["name"].asString(), "Updated Test Device 3");
    EXPECT_EQ(response_data["device"]["status"].asString(), "online");
}

// Test: Delete device
TEST_F(DeviceControllerTest, DeleteDeviceSuccess) {
    // Create device first
    Device device;
    device.device_id = "unittest_device_4";
    device.name = "Test Device 4";
    device.ip_address = "192.168.1.103";
    device.api_key = "test_key";
    device.status = "offline";

    DeviceRepository::getInstance().createDevice(device);

    // Delete it
    DeviceController controller;

    bool callback_called = false;
    Json::Value response_data;

    auto req = HttpRequest::newHttpRequest();

    controller.deleteDevice(req, [&](const HttpResponsePtr& resp) {
        callback_called = true;
        std::string body(resp->getBody());
        Json::Reader reader;
        reader.parse(body, response_data);
    }, "unittest_device_4");

    EXPECT_TRUE(callback_called);
    EXPECT_TRUE(response_data["success"].asBool());

    // Verify it's deleted
    auto deleted_device = DeviceRepository::getInstance().getDeviceById("unittest_device_4");
    EXPECT_FALSE(deleted_device.has_value());
}

// A deleted device has to leave Home Assistant too, or its retained discovery
// configs keep it there as a dead device. deleteDevice hands the id to the
// registered removal (DiscoveryPublisher::removeDevice in the service; what
// that clears is in test_discovery_publisher) once the delete succeeded, and
// not when there was nothing to delete.
TEST_F(DeviceControllerTest, DeleteDeviceRemovesItFromHomeAssistant) {
    std::vector<std::string> removed;
    DeviceController::setDiscoveryRemove(
        [&removed](const std::string& device_id) { removed.push_back(device_id); });

    Device device;
    device.device_id = "unittest_device_6";
    device.name = "Test Device 6";
    device.ip_address = "192.168.1.105";
    device.api_key = "test_key";
    device.status = "online";
    ASSERT_TRUE(DeviceRepository::getInstance().createDevice(device).has_value());

    DeviceController controller;
    HttpStatusCode status_code = k500InternalServerError;
    controller.deleteDevice(HttpRequest::newHttpRequest(),
                            [&](const HttpResponsePtr& resp) { status_code = resp->getStatusCode(); },
                            "unittest_device_6");

    EXPECT_EQ(status_code, k200OK);
    EXPECT_EQ(removed, std::vector<std::string>{"unittest_device_6"});

    // Deleting it again finds nothing, and removes nothing from anywhere.
    controller.deleteDevice(HttpRequest::newHttpRequest(),
                            [&](const HttpResponsePtr& resp) { status_code = resp->getStatusCode(); },
                            "unittest_device_6");

    EXPECT_EQ(status_code, k404NotFound);
    EXPECT_EQ(removed.size(), 1u);
}

// Test: Get device status
TEST_F(DeviceControllerTest, GetDeviceStatusSuccess) {
    // Create device first
    Device device;
    device.device_id = "unittest_device_5";
    device.name = "Test Device 5";
    device.ip_address = "192.168.1.104";
    device.api_key = "test_key";
    device.status = "online";

    DeviceRepository::getInstance().createDevice(device);

    // Get status
    DeviceController controller;

    bool callback_called = false;
    Json::Value response_data;

    auto req = HttpRequest::newHttpRequest();

    controller.getDeviceStatus(req, [&](const HttpResponsePtr& resp) {
        callback_called = true;
        std::string body(resp->getBody());
        Json::Reader reader;
        reader.parse(body, response_data);
    }, "unittest_device_5");

    EXPECT_TRUE(callback_called);
    EXPECT_TRUE(response_data["success"].asBool());
    EXPECT_EQ(response_data["device_id"].asString(), "unittest_device_5");
    EXPECT_EQ(response_data["status"].asString(), "online");
}

// Test: Get non-existent device returns 404
TEST_F(DeviceControllerTest, GetNonExistentDeviceReturns404) {
    DeviceController controller;

    bool callback_called = false;
    HttpStatusCode status_code;
    Json::Value response_data;

    auto req = HttpRequest::newHttpRequest();

    controller.getDeviceById(req, [&](const HttpResponsePtr& resp) {
        callback_called = true;
        status_code = resp->getStatusCode();
        std::string body(resp->getBody());
        Json::Reader reader;
        reader.parse(body, response_data);
    }, "nonexistent_device_xyz");

    EXPECT_TRUE(callback_called);
    EXPECT_EQ(status_code, k404NotFound);
    EXPECT_FALSE(response_data["success"].asBool());
}

int main(int argc, char **argv) {
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
