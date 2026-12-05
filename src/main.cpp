#include <drogon/drogon.h>
#include <cstdio>
#include <iostream>
#include <fstream>
#include <csignal>
#include <filesystem>
#include <thread>
#include <atomic>
#include <chrono>
#include "utils/ConfigManager.h"
#include "utils/AppConfig.h"
#include "database/IDatabase.h"
#include "database/SQLiteDatabase.h"
#ifdef WITH_POSTGRESQL
#include "database/PostgresDatabase.h"
#endif
#include "repositories/DeviceRepository.h"
#include "repositories/AppsRepository.h"
#include "api/StatsController.h"
#include "mqtt/MQTTClient.h"
#include "mqtt/DiscoveryPublisher.h"
#include "mqtt/CommandHandler.h"
#include "api/DeviceController.h"
#include "api/CommandController.h"
#include "api/PairingController.h"
#include "api/AppsController.h"
#include "api/VoiceController.h"
#include "services/AppSyncService.h"
#include "services/DiscoveryService.h"
#include "services/VoiceService.h"

using namespace drogon;
using namespace hms_firetv;

// The version the start banner, /health and /status report. VERSION and
// CHANGELOG.md carry the same number.
static constexpr const char* SERVICE_VERSION = "1.2.3";

void signalHandler(int signal) {
    std::cout << "\nReceived signal " << signal << ", shutting down gracefully..." << std::endl;
    app().quit();
}

int main() {
    // Under systemd stdout is a pipe, so it is block-buffered: lines reached
    // the journal in batches stamped with the flush time, not the time they
    // happened. Line-buffer it so the journal's timestamps are real.
    setvbuf(stdout, nullptr, _IOLBF, 0);

    std::signal(SIGINT, signalHandler);
    std::signal(SIGTERM, signalHandler);

    std::cout << "================================================================================\n";
    std::cout << "Starting HMS FireTV v" << SERVICE_VERSION << "\n";
    std::cout << "================================================================================\n";

    try {
        // Load configuration
        std::string api_host     = ConfigManager::getEnv("API_HOST", "0.0.0.0");
        int api_port             = ConfigManager::getEnvInt("API_PORT", 8888);
        int thread_num           = ConfigManager::getEnvInt("THREAD_NUM", 4);
        int idle_timeout         = ConfigManager::getEnvInt("IDLE_CONNECTION_TIMEOUT", 60);
        std::string log_level    = ConfigManager::getEnv("LOG_LEVEL", "info");
        std::string mqtt_broker  = ConfigManager::getEnv("MQTT_BROKER_HOST", "localhost");
        int mqtt_port            = ConfigManager::getEnvInt("MQTT_BROKER_PORT", 1883);
        std::string mqtt_user    = ConfigManager::getEnv("MQTT_USER", "");
        std::string mqtt_pass    = ConfigManager::getEnv("MQTT_PASS", "");
        std::string mqtt_addr    = "tcp://" + mqtt_broker + ":" + std::to_string(mqtt_port);

        // Voice: text-to-speech for the Alexa channel. Configured on the
        // server, never compiled in - leaving TTS_HOST unset just disables
        // speaking text, and the audio/relay voice modes keep working.
        std::string tts_host     = ConfigManager::getEnv("TTS_HOST", "");
        int tts_port             = ConfigManager::getEnvInt("TTS_PORT", 10200);
        std::string tts_voice    = ConfigManager::getEnv("TTS_VOICE", "");

        // Database config (SQLite by default; PostgreSQL if DB_HOST + DB_NAME set)
        AppConfig config;
        config.applyEnvFallbacks();
        if (config.database.sqlite_path.empty()) {
            const char* home = getenv("HOME");
            config.database.sqlite_path = std::string(home ? home : "/tmp") + "/.hms-firetv/firetv.db";
        }

        std::cout << "Configuration:\n";
        std::cout << "  API: " << api_host << ":" << api_port << "\n";
        std::cout << "  DB type: " << config.database.type << "\n";
        if (config.database.type == "sqlite")
            std::cout << "  DB path: " << config.database.sqlite_path << "\n";
        else
            std::cout << "  DB host: " << config.database.host << ":" << config.database.port
                      << "/" << config.database.name << "\n";
        std::cout << "  MQTT: " << mqtt_addr << "\n";
        std::cout << "  TTS: " << (tts_host.empty()
                                       ? std::string("not configured (set TTS_HOST)")
                                       : tts_host + ":" + std::to_string(tts_port))
                  << "\n";
        std::cout << "--------------------------------------------------------------------------------\n";

        VoiceService::getInstance().configureTts(tts_host, tts_port, tts_voice);

        // Create database backend
        std::cout << "Initializing services...\n";
        std::shared_ptr<IDatabase> db;
        if (config.database.type == "postgresql") {
#ifdef WITH_POSTGRESQL
            db = std::make_shared<PostgresDatabase>(config.database.host, config.database.port,
                                                    config.database.name, config.database.user,
                                                    config.database.password);
#else
            std::cerr << "  PostgreSQL requested but not compiled in — use -DBUILD_WITH_POSTGRESQL=ON\n";
            return 1;
#endif
        } else {
            std::filesystem::create_directories(
                std::filesystem::path(config.database.sqlite_path).parent_path());
            db = std::make_shared<SQLiteDatabase>(config.database.sqlite_path);
        }

        if (!db->connect()) {
            std::cerr << "  Database connection failed — service will continue degraded\n";
        } else {
            std::cout << "  ✓ Database connected (" << config.database.type << ")\n";
        }

        // Inject DB into repositories and StatsController
        DeviceRepository::setDatabase(db);
        AppsRepository::setDatabase(db);
        StatsController::setDatabase(db);
        PairingController::setDatabase(db);

        // Initialize background logger
        CommandController::initBackgroundLogger();
        std::cout << "  ✓ Background logger initialized\n";

        // MQTT — connect in background so startup is never blocked by broker availability
        auto mqtt_client = std::make_shared<MQTTClient>("hms_firetv");
        std::atomic<bool> mqtt_stop{false};

        auto mqtt_thread = std::thread([mqtt_client, mqtt_addr, mqtt_user, mqtt_pass, &mqtt_stop]() {
            while (!mqtt_stop.load()) {
                try {
                    if (mqtt_client->connect(mqtt_addr, mqtt_user, mqtt_pass)) {
                        std::cout << "  ✓ MQTT client connected\n";
                        auto discovery_publisher = std::make_shared<DiscoveryPublisher>(*mqtt_client);
                        auto command_handler = std::make_shared<CommandHandler>();

                        try {
                            auto devices = DeviceRepository::getInstance().getAllDevices();
                            int published = 0;
                            for (const auto& device : devices)
                                if (discovery_publisher->publishDevice(device)) published++;
                            std::cout << "  ✓ Published discovery for " << published << "/" << devices.size() << " devices\n";
                        } catch (const std::exception& e) {
                            std::cerr << "  ⚠ Discovery publish failed: " << e.what() << "\n";
                        }

                        mqtt_client->registerTopicCallback("homeassistant/status",
                            [discovery_publisher](const std::string&, const std::string& payload) {
                                if (payload == "online") {
                                    try {
                                        auto devices = DeviceRepository::getInstance().getAllDevices();
                                        int published = 0;
                                        for (const auto& d : devices)
                                            if (discovery_publisher->publishDevice(d)) published++;
                                        std::cout << "[HA_STATUS] Republished " << published << "/" << devices.size() << " devices\n";
                                    } catch (...) {}
                                }
                            });

                        // Let every app sync (the HA button over MQTT, or
                        // POST /apps/sync) refresh the HA app picker in place:
                        // a select's options only change when its discovery
                        // payload is republished.
                        AppSyncService::setOnSynced(
                            [discovery_publisher](const std::string& device_id) {
                                try {
                                    auto d = DeviceRepository::getInstance().getDeviceById(device_id);
                                    if (d.has_value()) discovery_publisher->publishDevice(*d);
                                } catch (const std::exception& e) {
                                    std::cerr << "[main] Discovery republish failed: " << e.what() << "\n";
                                }
                            });

                        // A device deleted over REST leaves Home Assistant
                        // too: its retained configs and availability are
                        // cleared, or HA keeps it as a dead device.
                        DeviceController::setDiscoveryRemove(
                            [discovery_publisher](const std::string& device_id) {
                                try {
                                    discovery_publisher->removeDevice(device_id);
                                } catch (const std::exception& e) {
                                    std::cerr << "[main] Discovery removal failed: " << e.what() << "\n";
                                }
                            });

                        mqtt_client->subscribeToAllCommands(
                            [command_handler](const std::string& device_id, const Json::Value& payload) {
                                command_handler->handleCommand(device_id, payload);
                            });
                        std::cout << "  ✓ Subscribed to all command topics\n";

                        // Paho handles reconnect from here — thread's job is done
                        return;
                    }
                } catch (const std::exception& e) {
                    std::cerr << "  ✗ MQTT connect error: " << e.what() << "\n";
                }
                std::cerr << "  ✗ MQTT unavailable — retrying in 10s\n";
                for (int i = 0; i < 10 && !mqtt_stop.load(); i++)
                    std::this_thread::sleep_for(std::chrono::seconds(1));
            }
        });
        mqtt_thread.detach();

        // Device discovery
        std::string discovery_subnet = ConfigManager::getEnv("DISCOVERY_SUBNET", "192.168.1");
        int discovery_interval = ConfigManager::getEnvInt("DISCOVERY_INTERVAL", 300);
        DiscoveryService::initialize(discovery_subnet, discovery_interval);
        DiscoveryService::getInstance().setMqttClient(mqtt_client);
        DiscoveryService::getInstance().start();
        std::cout << "  ✓ DiscoveryService started (every " << discovery_interval << "s)\n";

        std::cout << "Services initialized\n";
        std::cout << "--------------------------------------------------------------------------------\n";

        // HTTP server
        app().setLogLevel(trantor::Logger::LogLevel::kInfo)
            .addListener(api_host, api_port)
            .setThreadNum(thread_num)
            .setIdleConnectionTimeout(idle_timeout)
            .setMaxConnectionNum(10000)
            .setMaxConnectionNumPerIP(0)
            .setClientMaxBodySize(10 * 1024 * 1024)
            .setDocumentRoot("./static")
            .setStaticFilesCacheTime(3600);

        // Optional TLS listener.
        //
        // Needed for the live microphone relay: browsers only hand a
        // microphone to a secure context, so the capture page and its
        // WebSocket have to be https:// and wss://. A self-signed
        // certificate is fine - the browser asks once and the page is then a
        // secure context like any other.
        //
        // Unset API_SSL_PORT and the service is plain HTTP exactly as before.
        int ssl_port = ConfigManager::getEnvInt("API_SSL_PORT", 0);
        if (ssl_port > 0) {
            std::string cert = ConfigManager::getEnv("API_SSL_CERT", "");
            std::string key  = ConfigManager::getEnv("API_SSL_KEY", "");

            if (cert.empty() || key.empty()) {
                std::cerr << "  ⚠ API_SSL_PORT set but API_SSL_CERT / API_SSL_KEY are not"
                             " — TLS listener not started\n";
            } else if (!std::filesystem::exists(cert) || !std::filesystem::exists(key)) {
                std::cerr << "  ⚠ TLS certificate or key missing (" << cert << ", " << key
                          << ") — TLS listener not started\n";
            } else {
                app().addListener(api_host, ssl_port, true, cert, key);
                std::cout << "  ✓ TLS listener on " << api_host << ":" << ssl_port
                          << " (microphone relay needs this)\n";
            }
        }

        // SPA fallback
        std::string spa_fallback;
        {
            std::ifstream ifs("./static/index.html");
            if (ifs.good())
                spa_fallback = std::string(std::istreambuf_iterator<char>(ifs), {});
        }
        if (!spa_fallback.empty()) {
            app().setCustomErrorHandler(
                [spa_fallback](HttpStatusCode code, const HttpRequestPtr& req) -> HttpResponsePtr {
                    if (code == k404NotFound) {
                        const auto& path = req->path();
                        if (path.find("/api/") == 0 || path == "/health" || path == "/status") {
                            Json::Value err; err["success"] = false; err["error"] = "Not found: " + path;
                            return HttpResponse::newHttpJsonResponse(err);
                        }
                        auto resp = HttpResponse::newHttpResponse();
                        resp->setStatusCode(k200OK);
                        resp->setContentTypeCode(CT_TEXT_HTML);
                        resp->setBody(spa_fallback);
                        return resp;
                    }
                    return nullptr;
                });
        }

        // Health endpoint
        app().registerHandler("/health",
            [mqtt_client, &config, db](const HttpRequestPtr&,
                std::function<void(const HttpResponsePtr&)>&& callback) {
                Json::Value r;
                r["service"] = "HMS FireTV";
                r["version"] = SERVICE_VERSION;
                r["db_type"] = config.database.type;
                bool db_ok   = db && db->isConnected();
                bool mqtt_ok = mqtt_client && mqtt_client->isConnected();
                r["database"] = db_ok ? "connected" : "disconnected";
                r["mqtt"]     = mqtt_ok ? "connected" : "disconnected";
                r["status"]   = (db_ok && mqtt_ok) ? "healthy" : "degraded";
                auto resp = HttpResponse::newHttpJsonResponse(r);
                resp->setStatusCode((db_ok && mqtt_ok) ? k200OK : k503ServiceUnavailable);
                callback(resp);
            }, {Get});

        // Status endpoint
        app().registerHandler("/status",
            [mqtt_client, &config, db, mqtt_addr](const HttpRequestPtr&,
                std::function<void(const HttpResponsePtr&)>&& callback) {
                Json::Value r;
                r["service"] = "HMS FireTV";
                r["version"] = SERVICE_VERSION;
                r["status"]  = "running";
                bool db_ok   = db && db->isConnected();
                bool mqtt_ok = mqtt_client && mqtt_client->isConnected();
                r["connections"]["database"] = db_ok ? "connected" : "disconnected";
                r["connections"]["mqtt"]     = mqtt_ok ? "connected" : "disconnected";
                r["config"]["db_type"]       = config.database.type;
                r["config"]["mqtt_broker"]   = mqtt_addr;
                try {
                    auto devices = DeviceRepository::getInstance().getAllDevices();
                    int paired = 0, online = 0;
                    for (const auto& d : devices) {
                        if (d.isPaired()) paired++;
                        if (d.isOnline()) online++;
                    }
                    r["devices"]["total"]  = static_cast<int>(devices.size());
                    r["devices"]["paired"] = paired;
                    r["devices"]["online"] = online;
                } catch (...) {
                    r["devices"]["total"] = 0;
                }
                auto resp = HttpResponse::newHttpJsonResponse(r);
                resp->setStatusCode(k200OK);
                callback(resp);
            }, {Get});

        std::cout << "================================================================================\n";
        std::cout << "HMS FireTV ready on " << api_host << ":" << api_port << "\n";
        std::cout << "================================================================================\n";

        app().run();

        mqtt_stop.store(true);
        DiscoveryService::getInstance().stop();
        CommandController::shutdownBackgroundLogger();

    } catch (const std::exception& e) {
        std::cerr << "Fatal error: " << e.what() << std::endl;
        try { CommandController::shutdownBackgroundLogger(); } catch (...) {}
        return 1;
    }

    std::cout << "HMS FireTV shut down successfully\n";
    return 0;
}
