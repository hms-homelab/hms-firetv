#pragma once

#include "models/Device.h"
#include "mqtt/MQTTClient.h"
#include <json/json.h>
#include <string>

namespace hms_firetv {

/**
 * DiscoveryPublisher - Home Assistant MQTT Discovery
 *
 * Publishes device configuration to Home Assistant using MQTT Discovery protocol.
 * https://www.home-assistant.io/integrations/mqtt/#mqtt-discovery
 */
class DiscoveryPublisher {
public:
    /**
     * Constructor
     *
     * @param mqtt_client MQTT client for publishing
     */
    explicit DiscoveryPublisher(MQTTClient& mqtt_client);

    /**
     * Publish device discovery config to Home Assistant
     *
     * Retained configs for the device's buttons, its text input, its voice
     * entity and (once apps are synced) its app picker, plus its availability.
     *
     * @param device Device to publish
     * @return true if published successfully
     */
    bool publishDevice(const Device& device);

    /**
     * Remove device from Home Assistant
     *
     * Publishes an empty retained message to every config topic
     * publishDevice() can create for the device, then clears its retained
     * availability, so neither the broker nor Home Assistant keeps it.
     *
     * @param device_id Device identifier
     * @return true if every clear was published
     */
    bool removeDevice(const std::string& device_id);

    /**
     * Publish availability for device
     *
     * @param device_id Device identifier
     * @param online true for "online", false for "offline"
     * @return true if published successfully
     */
    bool publishAvailability(const std::string& device_id, bool online);

private:
    /**
     * Build button configuration JSON (matching Python service)
     *
     * @param device Device to build config for
     * @param button_id Button identifier (e.g., "up", "play", "volume_up")
     * @return Button configuration
     */
    Json::Value buildButtonConfig(const Device& device, const std::string& button_id);

    /**
     * Build device info for HA (matching Python discovery.py)
     *
     * @param device Device
     * @return Device info JSON
     */
    Json::Value buildDeviceInfo(const Device& device);

    /**
     * Publish text entity for keyboard input
     *
     * @param device Device to publish text entity for
     * @return true if published successfully
     */
    bool publishTextEntity(const Device& device);

    /**
     * Publish the app picker.
     *
     * A `select` entity whose options are the apps actually installed on the
     * device, read from the database (AppSyncService fills it from the
     * device's own appsV2 list). Without this, launching an app from Home
     * Assistant meant knowing an Android package name.
     *
     * @return true if published, false if the device has no synced apps yet
     */
    bool publishAppSelect(const Device& device);

    /**
     * Publish the voice text entity.
     *
     * Typing here speaks the text to Alexa - the service synthesises it and
     * streams the audio to the device, because the voice channel takes audio
     * and never text.
     */
    bool publishVoiceEntity(const Device& device);

    // MQTT client reference
    MQTTClient& mqtt_client_;
};

} // namespace hms_firetv
