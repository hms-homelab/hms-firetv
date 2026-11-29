#pragma once

#include <drogon/HttpController.h>
#include "models/Device.h"
#include "services/DiscoveryService.h"
#include <functional>
#include <mutex>
#include <string>

using namespace drogon;

namespace hms_firetv {

/**
 * DeviceController - REST API for device management
 *
 * Endpoints:
 * - GET    /api/devices          - List all devices
 * - GET    /api/devices/:id      - Get device by ID
 * - POST   /api/devices          - Create new device
 * - PUT    /api/devices/:id      - Update device
 * - DELETE /api/devices/:id      - Delete device
 */
class DeviceController : public drogon::HttpController<DeviceController> {
public:
    METHOD_LIST_BEGIN

    // List all devices
    ADD_METHOD_TO(DeviceController::listDevices, "/api/devices", Get);

    // Get device by ID
    ADD_METHOD_TO(DeviceController::getDeviceById, "/api/devices/{1}", Get);

    // Create new device
    ADD_METHOD_TO(DeviceController::createDevice, "/api/devices", Post);

    // Update device
    ADD_METHOD_TO(DeviceController::updateDevice, "/api/devices/{1}", Put);

    // Delete device
    ADD_METHOD_TO(DeviceController::deleteDevice, "/api/devices/{1}", Delete);

    // Get device status
    ADD_METHOD_TO(DeviceController::getDeviceStatus, "/api/devices/{1}/status", Get);

   //Discover device
    ADD_METHOD_TO(DeviceController::discoverDevices, "/api/devices/discover", Get);

    METHOD_LIST_END

    /**
     * List all devices
     * GET /api/devices
     */
    void listDevices(const HttpRequestPtr& req,
                    std::function<void(const HttpResponsePtr&)>&& callback);

    /**
     * Get device by ID
     * GET /api/devices/:id
     */
    void getDeviceById(const HttpRequestPtr& req,
                  std::function<void(const HttpResponsePtr&)>&& callback,
                  std::string device_id);

    /**
     * Create new device
     * POST /api/devices
     * Body: {"device_id": "...", "name": "...", "ip_address": "...", "api_key": "..."}
     */
    void createDevice(const HttpRequestPtr& req,
                     std::function<void(const HttpResponsePtr&)>&& callback);

    /**
     * Update device
     * PUT /api/devices/:id
     * Body: {"name": "...", "ip_address": "...", ...}
     */
    void updateDevice(const HttpRequestPtr& req,
                     std::function<void(const HttpResponsePtr&)>&& callback,
                     std::string device_id);

    /**
     * Delete device
     * DELETE /api/devices/:id
     */
    void deleteDevice(const HttpRequestPtr& req,
                     std::function<void(const HttpResponsePtr&)>&& callback,
                     std::string device_id);

    /**
     * Get device status
     * GET /api/devices/:id/status
     */
    void getDeviceStatus(const HttpRequestPtr& req,
                        std::function<void(const HttpResponsePtr&)>&& callback,
                        std::string device_id);

    /**
     *
     * Get new devices discovered on the  network
     * GET /api/devices/discover
     */
    void discoverDevices(const HttpRequestPtr& req,
                         std::function<void(const HttpResponsePtr&)>&& callback);

    /**
     * Register what deleteDevice() calls, with the device_id, to take a
     * deleted device out of Home Assistant (DiscoveryPublisher::removeDevice).
     *
     * Held as a callback rather than a DiscoveryPublisher reference for the
     * same reason as CommandHandler::setDiscoveryRepublish: the publisher is
     * created inside the MQTT connect thread, after this controller exists.
     * Until it is set, a delete removes the device from the database only.
     */
    static void setDiscoveryRemove(std::function<void(const std::string&)> callback);

private:
    // Takes a deleted device out of Home Assistant; see setDiscoveryRemove.
    static std::function<void(const std::string&)> discovery_remove_;
    static std::mutex discovery_remove_mutex_;

    /**
     * Convert Device model to JSON
     */
    Json::Value deviceToJson(const Device& device);

    Json::Value unregisteredDeviceToJson(const DiscoveredDevice& device);

    /**
     * Send error response
     */
    void sendError(std::function<void(const HttpResponsePtr&)>&& callback,
                   HttpStatusCode status,
                   const std::string& message);
};

} // namespace hms_firetv
