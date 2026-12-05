#pragma once

#include "repositories/DeviceRepository.h"
#include "mqtt/MQTTClient.h"
#include <string>
#include <vector>
#include <atomic>
#include <optional>
#include <thread>
#include <curl/curl.h>

namespace hms_firetv {

struct DiscoveredDevice {
    std::string ip_address;
    std::string hostname;
    bool has_wake_port;
    bool has_lightning;
    std::string dial_udn;  // empty when :60000/dd.xml did not answer
};

class DiscoveryService {
public:
    static void initialize(const std::string& subnet_prefix, int scan_interval_seconds = 300);
    static DiscoveryService& getInstance();

    DiscoveryService(const std::string& subnet_prefix,
                     int scan_interval_seconds = 300);
    ~DiscoveryService();

    DiscoveryService(const DiscoveryService&) = delete;
    DiscoveryService& operator=(const DiscoveryService&) = delete;

    void start();
    void stop();

    void setMqttClient(std::shared_ptr<MQTTClient> mqtt_client);

    void runOnce();

    std::vector<DiscoveredDevice> getUnregisteredDevices();

    // Public so tests can feed it a scan result without a network.
    void matchAndUpdate(const std::vector<DiscoveredDevice>& discovered);

    // The <UDN> of a DIAL device description, or "" if there is none.
    static std::string parseDialUdn(const std::string& dd_xml);

    // What a DIAL device description (:60000/dd.xml) says about a device.
    struct DialDescription {
        std::string udn;
        std::string manufacturer;
        std::string model;
        std::string friendly_name;
    };
    static DialDescription parseDialDescription(const std::string& dd_xml);

    // A Fire TV, by its DIAL description. Amazon's own Fire TVs are model
    // AFT* (a Cube is AFTGAZL / AFTR); a Fire TV Edition TV is made by
    // someone else (Albin's Insignia is NS-55F301NA25), and only Fire OS
    // answers DIAL on 60000. Any other Amazon model is not a Fire TV: an
    // Echo Show answers the same description as AEOHY.
    static bool isFireTvDial(const DialDescription& d);

private:
    void scanLoop();
    std::vector<DiscoveredDevice> scanSubnet();
    bool probeWakeEndpoint(const std::string& ip);
    // GET :60000/dd.xml. Answers while the device sleeps (even in the deep
    // sleep that closes 8009) and does not wake it. nullopt: no answer.
    static std::optional<DialDescription> fetchDial(const std::string& ip);

    static size_t WriteCallback(void* contents, size_t size, size_t nmemb, void* userp);

    std::string subnet_prefix_;
    int scan_interval_seconds_;
    std::atomic<bool> running_{false};
    std::thread scan_thread_;
    std::shared_ptr<MQTTClient> mqtt_client_;
};

} // namespace hms_firetv
