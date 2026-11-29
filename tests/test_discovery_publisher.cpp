#include <gtest/gtest.h>
#include "mqtt/DiscoveryPublisher.h"
#include "mqtt/MQTTClient.h"
#include "repositories/AppsRepository.h"
#include "repositories/DeviceRepository.h"
#include "database/SQLiteDatabase.h"
#include <mqtt/async_client.h>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <ctime>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using namespace hms_firetv;

namespace {

/** These tests need a live broker, so they are opt-in like test_mqtt_client:
 *  set TEST_MQTT_BROKER (e.g. tcp://127.0.0.1:18842), and TEST_MQTT_USER /
 *  TEST_MQTT_PASS if it wants credentials. Unset, they are skipped.
 *
 *  They publish RETAINED Home Assistant discovery configs, so point them at a
 *  throwaway broker, never at the one Home Assistant listens to: test devices
 *  left on that broker show up in Home Assistant as devices of their own. */
std::string envOr(const char* name, const char* fallback) {
    const char* v = std::getenv(name);
    return (v && *v) ? v : fallback;
}
std::string broker() { return envOr("TEST_MQTT_BROKER", ""); }
std::string user()   { return envOr("TEST_MQTT_USER", ""); }
std::string pass()   { return envOr("TEST_MQTT_PASS", ""); }

std::string uniqueId(const std::string& prefix) {
    static std::atomic<int> counter{0};
    return prefix + "_" + std::to_string(std::time(nullptr)) + "_" + std::to_string(counter++);
}

mqtt::connect_options probeOptions() {
    mqtt::connect_options options;
    options.set_clean_session(true);
    if (!user().empty()) {
        options.set_user_name(user());
        options.set_password(pass());
    }
    return options;
}

using Retained = std::map<std::string, std::string>;  // topic -> payload

// The device's discovery configs, homeassistant/<component>/colada/<device_id>_<entity>/config,
// and its availability, maestro_hub/firetv/<device_id>/availability.
bool belongsTo(const std::string& topic, const std::string& device_id) {
    if (topic == "maestro_hub/firetv/" + device_id + "/availability") return true;

    std::vector<std::string> levels;
    std::stringstream stream(topic);
    for (std::string level; std::getline(stream, level, '/');) levels.push_back(level);
    return levels.size() == 5 && levels[0] == "homeassistant" && levels[2] == "colada" &&
           levels[4] == "config" && levels[3].rfind(device_id + "_", 0) == 0;
}

/**
 * What a client connecting now is handed for one device: every retained
 * discovery config and availability of it. This is what Home Assistant gets
 * when it starts. Each call connects a brand-new client, so nothing seen
 * earlier can pass for the broker's current state.
 */
Retained retainedFor(const std::string& device_id) {
    struct Seen {
        std::mutex mutex;
        std::condition_variable arrived;
        Retained retained;
        bool marker = false;
    };
    auto seen = std::make_shared<Seen>();
    const std::string marker_topic = "test/hms_firetv/probe/" + uniqueId("marker");

    mqtt::async_client probe(broker(), uniqueId("hms_firetv_test_probe"));
    probe.set_message_callback([seen, device_id, marker_topic](mqtt::const_message_ptr msg) {
        std::lock_guard<std::mutex> lock(seen->mutex);
        if (msg->get_topic() == marker_topic) {
            seen->marker = true;
            seen->arrived.notify_all();
        } else if (msg->is_retained() && belongsTo(msg->get_topic(), device_id)) {
            seen->retained[msg->get_topic()] = msg->to_string();
        }
    });
    probe.connect(probeOptions())->wait();
    probe.subscribe(marker_topic, 1)->wait();
    // '+' has to fill a whole topic level, so this takes every colada config
    // and belongsTo() keeps the device's own.
    probe.subscribe("homeassistant/+/colada/+/config", 1)->wait();
    probe.subscribe("maestro_hub/firetv/" + device_id + "/availability", 1)->wait();

    // The broker queues the retained messages while it handles the
    // subscriptions, so they reach the probe ahead of a marker sent after.
    auto marker = mqtt::make_message(marker_topic, "end");
    marker->set_qos(1);
    probe.publish(marker)->wait();

    std::unique_lock<std::mutex> lock(seen->mutex);
    const bool complete =
        seen->arrived.wait_for(lock, std::chrono::seconds(5), [&seen] { return seen->marker; });
    Retained retained = seen->retained;
    lock.unlock();
    probe.disconnect()->wait();

    EXPECT_TRUE(complete) << "the probe's marker never came back from " << broker();
    return retained;
}

/**
 * Returns once the broker has handled everything `client` published before
 * the call. MQTTClient publishes without waiting, and a broker handles one
 * client's messages in order, so when a marker sent now comes back to the
 * same client, every earlier publish has landed, the retained ones included.
 */
bool flushed(MQTTClient& client) {
    auto arrived = std::make_shared<std::atomic<bool>>(false);
    const std::string marker_topic = "test/hms_firetv/flush/" + uniqueId("marker");

    if (!client.subscribe(marker_topic,
                          [arrived](const std::string&, const std::string&) { *arrived = true; })) {
        return false;
    }
    if (!client.publish(marker_topic, "flush", 1, false)) return false;

    for (int i = 0; i < 50 && !*arrived; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    return *arrived;
}

// Deletes these retained messages from the broker.
void clearRetained(const Retained& retained) {
    if (retained.empty()) return;

    mqtt::async_client cleaner(broker(), uniqueId("hms_firetv_test_cleaner"));
    cleaner.connect(probeOptions())->wait();
    for (const auto& entry : retained) {
        auto clear = mqtt::make_message(entry.first, "");
        clear->set_qos(1);
        clear->set_retained(true);
        cleaner.publish(clear)->wait();
    }
    cleaner.disconnect()->wait();
}

std::string valueOf(const Retained& retained, const std::string& topic) {
    auto it = retained.find(topic);
    return it == retained.end() ? "<not retained>" : it->second;
}

std::string topicsOf(const Retained& retained) {
    std::string topics;
    for (const auto& entry : retained) topics += "  " + entry.first + "\n";
    return topics;
}

}  // namespace

class DiscoveryPublisherTest : public ::testing::Test {
protected:
    std::shared_ptr<SQLiteDatabase> db;
    std::unique_ptr<MQTTClient> client;
    Device deleted;  // the device the test deletes
    Device kept;     // a device that stays

    void SetUp() override {
        if (broker().empty()) {
            GTEST_SKIP() << "TEST_MQTT_BROKER not set; discovery publisher tests skipped";
        }

        // In memory, like the other tests. The publisher reads the app list
        // from it for the app picker.
        db = std::make_shared<SQLiteDatabase>(":memory:");
        ASSERT_TRUE(db->connect());
        DeviceRepository::setDatabase(db);
        AppsRepository::setDatabase(db);

        deleted = makeDevice("unittest_ghost_tv", "Unit Test Ghost TV", "192.0.2.30");
        kept = makeDevice("unittest_kept_tv", "Unit Test Kept TV", "192.0.2.31");

        client = std::make_unique<MQTTClient>("unittest_discovery_publisher");
        ASSERT_TRUE(client->connect(broker(), user(), pass())) << "cannot reach " << broker();
    }

    void TearDown() override {
        if (!client || !client->isConnected()) return;
        // Leave nothing retained for the test devices, also when an
        // assertion failed half way.
        clearRetained(retainedFor(deleted.device_id));
        clearRetained(retainedFor(kept.device_id));
        client->disconnect();
    }

    // A device as the service holds it: in the database, online, and with an
    // app synced, so that the app picker is published too.
    static Device makeDevice(const std::string& id, const std::string& name, const std::string& ip) {
        Device device;
        device.device_id = id;
        device.name = name;
        device.ip_address = ip;
        device.api_key = "test_key";
        device.status = "online";
        EXPECT_TRUE(DeviceRepository::getInstance().createDevice(device).has_value());

        DeviceApp app;
        app.device_id = id;
        app.package_name = "com.example.player";
        app.app_name = "Example Player";
        EXPECT_TRUE(AppsRepository::getInstance().addApp(app));
        return device;
    }
};

// Deleting a device has to take it out of Home Assistant. Its discovery
// configs and its availability are RETAINED, so whatever the broker still
// holds after the delete, Home Assistant brings back as a device on its next
// start: the ghost devices. DeviceController::deleteDevice calls this.
TEST_F(DiscoveryPublisherTest, RemoveDeviceLeavesNothingRetainedForTheDevice) {
    DiscoveryPublisher publisher(*client);
    ASSERT_TRUE(publisher.publishDevice(deleted));
    ASSERT_TRUE(publisher.publishDevice(kept));
    ASSERT_TRUE(flushed(*client));

    // What publishDevice() left on the broker, checked so that the test
    // cannot pass by publishing nothing: every kind of entity, and online.
    const Retained before = retainedFor(deleted.device_id);
    EXPECT_EQ(before.count("homeassistant/button/colada/unittest_ghost_tv_up/config"), 1u);
    EXPECT_EQ(before.count("homeassistant/text/colada/unittest_ghost_tv_text_input/config"), 1u);
    EXPECT_EQ(before.count("homeassistant/text/colada/unittest_ghost_tv_voice/config"), 1u);
    EXPECT_EQ(before.count("homeassistant/select/colada/unittest_ghost_tv_app/config"), 1u);
    EXPECT_EQ(valueOf(before, "maestro_hub/firetv/unittest_ghost_tv/availability"), "online");
    const Retained kept_before = retainedFor(kept.device_id);
    ASSERT_FALSE(kept_before.empty());

    EXPECT_TRUE(publisher.removeDevice(deleted.device_id));
    ASSERT_TRUE(flushed(*client));

    // A client connecting now, as Home Assistant does when it starts, is
    // handed nothing for the deleted device...
    const Retained after = retainedFor(deleted.device_id);
    EXPECT_TRUE(after.empty()) << after.size() << " of " << before.size()
                               << " retained messages outlived the delete:\n" << topicsOf(after);

    // ...and everything it had for the other device.
    EXPECT_EQ(retainedFor(kept.device_id), kept_before);
}

int main(int argc, char **argv) {
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
