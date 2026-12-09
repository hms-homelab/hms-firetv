#include "clients/LightningClient.h"
#include "utils/WakeOnLan.h"   // house platform SDD-006
#include <thread>
#include <iostream>
#include <sstream>
#include <chrono>
#include <json/json.h>

namespace hms_firetv {

// ============================================================================
// CONSTRUCTOR / DESTRUCTOR
// ============================================================================

LightningClient::LightningClient(const std::string& ip_address,
                                   const std::string& api_key,
                                   const std::string& client_token)
    : ip_address_(ip_address),
      api_key_(api_key),
      client_token_(client_token),
      base_url_("https://" + ip_address + ":8080"),
      wake_url_("http://" + ip_address + ":8009/apps/FireTVRemote") {

    // Initialize CURL handle
    curl_ = curl_easy_init();
    if (!curl_) {
        std::cerr << "[LightningClient] Failed to initialize CURL" << std::endl;
    }

    std::cout << "[LightningClient] Initialized for device at " << ip_address << std::endl;
}

LightningClient::~LightningClient() {
    if (curl_) {
        curl_easy_cleanup(curl_);
    }
}

// ============================================================================
// PAIRING / AUTHENTICATION
// ============================================================================

bool LightningClient::wakeDevice() {
    std::cout << "[LightningClient] Waking device " << ip_address_ << std::endl;

    // House platform SDD-006: in DEEP standby 8009 is closed and the DIAL wake
    // below cannot reach the device, but its card still answers ARP. The probe
    // makes the kernel resolve the MAC; a magic packet brings 8009 back.
    if (!wol::tcpOpen(ip_address_, 8009, 1000)) {
        if (const auto mac = wol::macFromHost(ip_address_); mac && wol::sendMagicPacket(*mac, ip_address_)) {
            std::cout << "[LightningClient] " << ip_address_
                      << " in deep standby: Wake-on-LAN sent, waiting for 8009" << std::endl;
            bool up = false;
            for (int i = 0; i < 20 && !up; ++i) {
                std::this_thread::sleep_for(std::chrono::seconds(1));
                up = wol::tcpOpen(ip_address_, 8009, 1000);
            }
            std::cout << "[LightningClient] " << ip_address_
                      << (up ? " answers on 8009 after Wake-on-LAN" : " still silent on 8009 after Wake-on-LAN")
                      << std::endl;
        }
    }

    auto result = executePost(wake_url_, "", WAKE_TIMEOUT, false, /*allow_wake=*/false);

    // 200, 201, 204 are all success
    bool success = result.status_code == 200 ||
                   result.status_code == 201 ||
                   result.status_code == 204;

    if (success) {
        std::cout << "[LightningClient] Device wake successful ("
                  << result.response_time_ms << "ms)" << std::endl;
    } else {
        std::cout << "[LightningClient] Device wake failed or already awake" << std::endl;
    }

    return success;
}

bool LightningClient::displayPin(const std::string& friendly_name) {
    std::cout << "[LightningClient] Displaying PIN on " << ip_address_ << std::endl;

    Json::Value payload;
    payload["friendlyName"] = friendly_name;

    Json::StreamWriterBuilder writer;
    std::string json_body = Json::writeString(writer, payload);

    std::string url = base_url_ + "/v1/FireTV/pin/display";
    auto result = executePost(url, json_body, COMMAND_TIMEOUT, false);

    if (result.success) {
        std::cout << "[LightningClient] PIN display triggered on " << ip_address_
                  << " HTTP " << result.status_code
                  << " (" << result.response_time_ms << "ms)" << std::endl;
        return true;
    }

    std::cerr << "[LightningClient] Failed to display PIN on " << ip_address_
              << " — HTTP " << result.status_code
              << (result.error.has_value() ? " (" + result.error.value() + ")" : "")
              << std::endl;
    return false;
}

std::string LightningClient::verifyPin(const std::string& pin) {
    auto outcome = verifyPinDetailed(pin);
    return outcome.status == PinVerifyStatus::Paired ? outcome.token : "";
}

PinVerifyResult LightningClient::interpretPinVerify(const CommandResult& result) {
    PinVerifyResult out;
    out.http_status = result.status_code;

    if (!result.success || !result.response_body.isObject() ||
        !result.response_body.isMember("description") ||
        !result.response_body["description"].isString()) {
        out.status = PinVerifyStatus::Failed;
        return out;
    }

    std::string description = result.response_body["description"].asString();
    if (description.empty()) {
        out.status = PinVerifyStatus::WrongPin;
    } else if (description == "OK") {
        out.status = PinVerifyStatus::Pending;
    } else {
        out.status = PinVerifyStatus::Paired;
        out.token = description;
    }
    return out;
}

PinVerifyResult LightningClient::verifyPinDetailed(const std::string& pin) {
    // The PIN and the token are credentials; neither goes to the log.
    std::cout << "[LightningClient] Verifying PIN on " << ip_address_ << std::endl;

    Json::Value payload;
    payload["pin"] = pin;

    Json::StreamWriterBuilder writer;
    std::string json_body = Json::writeString(writer, payload);

    std::string url = base_url_ + "/v1/FireTV/pin/verify";
    auto result = executePost(url, json_body, COMMAND_TIMEOUT, false);
    auto outcome = interpretPinVerify(result);

    switch (outcome.status) {
        case PinVerifyStatus::Paired:
            client_token_ = outcome.token;
            std::cout << "[LightningClient] PIN verified, token issued ("
                      << result.response_time_ms << "ms)" << std::endl;
            break;
        case PinVerifyStatus::WrongPin:
            std::cout << "[LightningClient] Device rejected the PIN" << std::endl;
            break;
        case PinVerifyStatus::Pending:
            std::cout << "[LightningClient] PIN accepted, token pending..." << std::endl;
            break;
        case PinVerifyStatus::Failed:
            std::cerr << "[LightningClient] Failed to verify PIN on " << ip_address_
                      << " — HTTP " << result.status_code
                      << (result.error.has_value() ? " (" + result.error.value() + ")" : "")
                      << std::endl;
            break;
    }
    return outcome;
}

bool LightningClient::isAuthRejection(int status_code) {
    return status_code == 401 || status_code == 403;
}

TokenCheck LightningClient::interpretTokenCheck(const CommandResult& result) {
    if (isAuthRejection(result.status_code)) return TokenCheck::Rejected;
    if (result.success) return TokenCheck::Valid;
    return TokenCheck::Inconclusive;
}

TokenCheck LightningClient::checkToken() {
    if (client_token_.empty()) return TokenCheck::Inconclusive;

    // No wake (it would switch the TV on) and no auth report (the caller of
    // a check is the one acting on its answer).
    auto result = executeGet(base_url_ + "/v1/FireTV/status", HEALTH_TIMEOUT,
                             /*allow_wake=*/false, /*report_auth=*/false);
    auto check = interpretTokenCheck(result);

    std::cout << "[LightningClient] Token check on " << ip_address_ << ": "
              << (check == TokenCheck::Valid      ? "valid"
                  : check == TokenCheck::Rejected ? "rejected"
                                                  : "inconclusive")
              << " (HTTP " << result.status_code << ")" << std::endl;
    return check;
}

void LightningClient::setAuthRejectedHandler(std::function<void(const std::string&)> handler) {
    auth_rejected_handler_ = std::move(handler);
}

void LightningClient::reportAuthResult(const CommandResult& result, const std::string& token_sent) {
    if (token_sent.empty() || !auth_rejected_handler_) return;
    if (!isAuthRejection(result.status_code)) return;

    std::cerr << "[LightningClient] " << ip_address_ << " rejected the client token (HTTP "
              << result.status_code << ")" << std::endl;
    auth_rejected_handler_(token_sent);
}

void LightningClient::setClientToken(const std::string& token) {
    client_token_ = token;
}

std::string LightningClient::getClientToken() const {
    return client_token_;
}

// ============================================================================
// MEDIA CONTROLS
// ============================================================================

std::string LightningClient::buildScanBody(const std::string& direction) {
    Json::Value body;
    body["direction"] = (direction == "back" || direction == "backward") ? "backward" : "forward";
    body["durationInSeconds"] = "10";
    body["speed"] = "1";

    Json::StreamWriterBuilder writer;
    writer["indentation"] = "";
    return Json::writeString(writer, body);
}

std::string LightningClient::mediaWireAction(const std::string& action) {
    if (action == "pause" || action == "stop" || action == "play_pause") return "play";
    return action;
}

CommandResult LightningClient::sendMediaCommand(const std::string& requested,
                                                  const std::string& direction) {
    const std::string action = mediaWireAction(requested);
    std::string url = base_url_ + "/v1/media?action=" + action;

    std::string body;
    if (action == "scan") {
        body = buildScanBody(direction);
    }

    auto result = executePost(url, body);

    if (result.success) {
        std::cout << "[LightningClient] Media command '" << action
                  << "' sent (" << result.response_time_ms << "ms)" << std::endl;
    } else {
        std::cerr << "[LightningClient] Media command '" << action
                  << "' failed: " << result.status_code << std::endl;
    }

    return result;
}

CommandResult LightningClient::play() {
    return sendMediaCommand("play");
}

CommandResult LightningClient::pause() {
    // The device has no pause action; play is the documented toggle.
    return sendMediaCommand("play");
}

CommandResult LightningClient::scanForward() {
    return sendMediaCommand("scan", "forward");
}

CommandResult LightningClient::scanBackward() {
    return sendMediaCommand("scan", "backward");
}

// ============================================================================
// NAVIGATION CONTROLS
// ============================================================================

CommandResult LightningClient::sendNavigationCommand(const std::string& action) {
    std::string url = base_url_ + "/v1/FireTV?action=" + action;

    auto result = executePost(url);

    if (result.success) {
        std::cout << "[LightningClient] Navigation command '" << action
                  << "' sent (" << result.response_time_ms << "ms)" << std::endl;
    } else {
        std::cerr << "[LightningClient] Navigation command '" << action
                  << "' failed: " << result.status_code << std::endl;
    }

    return result;
}

CommandResult LightningClient::dpadUp() {
    return sendNavigationCommand("dpad_up");
}

CommandResult LightningClient::dpadDown() {
    return sendNavigationCommand("dpad_down");
}

CommandResult LightningClient::dpadLeft() {
    return sendNavigationCommand("dpad_left");
}

CommandResult LightningClient::dpadRight() {
    return sendNavigationCommand("dpad_right");
}

CommandResult LightningClient::select() {
    return sendNavigationCommand("select");
}

CommandResult LightningClient::home() {
    return sendNavigationCommand("home");
}

CommandResult LightningClient::back() {
    return sendNavigationCommand("back");
}

CommandResult LightningClient::menu() {
    return sendNavigationCommand("menu");
}

CommandResult LightningClient::sleep() {
    return sendNavigationCommand("sleep");
}

CommandResult LightningClient::powerToggle() {
    return sendNavigationCommand("power");
}

// ============================================================================
// APP LAUNCH
// ============================================================================

CommandResult LightningClient::sendNavigationCommand(const std::string& action,
                                                     const std::string& key_action_type) {
    std::string url  = base_url_ + "/v1/FireTV?action=" + action;
    std::string body = "{\"keyActionType\":\"" + key_action_type + "\"}";

    auto result = executePost(url, body);

    if (result.success) {
        std::cout << "[LightningClient] Navigation '" << action << "' "
                  << key_action_type << " sent (" << result.response_time_ms
                  << "ms)" << std::endl;
    } else {
        std::cerr << "[LightningClient] Navigation '" << action << "' "
                  << key_action_type << " failed: " << result.status_code
                  << std::endl;
    }
    return result;
}

CommandResult LightningClient::holdKey(const std::string& action) {
    return sendNavigationCommand(action, "keyDown");
}

CommandResult LightningClient::releaseKey(const std::string& action) {
    return sendNavigationCommand(action, "keyUp");
}

CommandResult LightningClient::listApps() {
    auto result = executeGet(base_url_ + "/v1/FireTV/appsV2");

    if (result.success) {
        std::cout << "[LightningClient] Listed apps ("
                  << result.response_time_ms << "ms)" << std::endl;
    } else {
        std::cerr << "[LightningClient] App list failed: "
                  << result.status_code << std::endl;
    }
    return result;
}

CommandResult LightningClient::voiceStart() {
    return executePost(base_url_ + "/v1/FireTV/voiceCommand?action=start");
}

CommandResult LightningClient::voiceStop() {
    return executePost(base_url_ + "/v1/FireTV/voiceCommand?action=stop");
}

CommandResult LightningClient::launchApp(const std::string& package_name) {
    std::string url = base_url_ + "/v1/FireTV/app/" + package_name;

    auto result = executePost(url);

    if (result.success) {
        std::cout << "[LightningClient] Launched app '" << package_name
                  << "' (" << result.response_time_ms << "ms)" << std::endl;
    } else {
        std::cerr << "[LightningClient] App launch failed: "
                  << result.status_code << std::endl;
    }

    return result;
}

// ============================================================================
// KEYBOARD INPUT
// ============================================================================

CommandResult LightningClient::sendKeyboardInput(const std::string& text) {
    return sendTextTo("keyboard", text);
}

CommandResult LightningClient::sendTextTo(const std::string& endpoint, const std::string& text) {
    // Build JSON payload
    Json::Value payload;
    payload["text"] = text;

    Json::StreamWriterBuilder writer;
    std::string json_body = Json::writeString(writer, payload);

    const std::string route = (endpoint == "text") ? "text" : "keyboard";
    std::string url = base_url_ + "/v1/FireTV/" + route;
    auto result = executePost(url, json_body);

    if (result.success) {
        std::cout << "[LightningClient] Text sent via /" << route << " ("
                  << result.response_time_ms << "ms)" << std::endl;
    } else {
        std::cerr << "[LightningClient] Text via /" << route << " failed: "
                  << result.status_code << std::endl;
    }

    return result;
}

// ============================================================================
// HEALTH CHECK
// ============================================================================

bool LightningClient::isLightningApiAvailable() {
    std::string url = base_url_ + "/v1/FireTV";
    // A reachability probe: whatever it answers is not a verdict on the token.
    // It must not wake either - it is what wakeAndWait() polls, and a probe
    // that woke and retried would call wakeAndWait() from inside itself.
    auto result = executeGet(url, HEALTH_TIMEOUT, /*allow_wake=*/false, /*report_auth=*/false);

    // Any response (even errors) means API is up
    return result.status_code > 0;
}

bool LightningClient::healthCheck() {
    auto result = executeGet(wake_url_, HEALTH_TIMEOUT, /*allow_wake=*/false, /*report_auth=*/false);

    // 200, 204, 404 are all good (means device is reachable)
    return result.status_code == 200 ||
           result.status_code == 204 ||
           result.status_code == 404;
}

// ============================================================================
// PRIVATE HELPERS
// ============================================================================

size_t LightningClient::WriteCallback(void* contents, size_t size, size_t nmemb, void* userp) {
    size_t total_size = size * nmemb;
    std::string* response = static_cast<std::string*>(userp);
    response->append(static_cast<char*>(contents), total_size);
    return total_size;
}

struct curl_slist* LightningClient::buildHeaders(bool include_token) {
    struct curl_slist* headers = nullptr;

    // Add API key
    std::string api_key_header = "X-Api-Key: " + api_key_;
    headers = curl_slist_append(headers, api_key_header.c_str());

    // Add client token if available and requested
    if (include_token && !client_token_.empty()) {
        std::string token_header = "X-Client-Token: " + client_token_;
        headers = curl_slist_append(headers, token_header.c_str());
    }

    // The official app sends the charset, and media?action=scan answers
    // "Bad arguments supplied" without it.
    headers = curl_slist_append(headers, "Content-Type: application/json; charset=utf-8");

    return headers;
}

CommandResult LightningClient::executeGet(const std::string& url, long timeout_seconds,
                                          bool allow_wake, bool report_auth) {
    CommandResult result;
    auto start_time = std::chrono::steady_clock::now();

    if (!curl_) {
        result.error = "CURL not initialized";
        return result;
    }

    std::string response_body;
    const std::string token_sent = client_token_;
    struct curl_slist* headers = buildHeaders(true);

    // Configure CURL
    curl_easy_reset(curl_);
    curl_easy_setopt(curl_, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl_, CURLOPT_HTTPGET, 1L);
    curl_easy_setopt(curl_, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl_, CURLOPT_WRITEFUNCTION, WriteCallback);
    curl_easy_setopt(curl_, CURLOPT_WRITEDATA, &response_body);
    curl_easy_setopt(curl_, CURLOPT_TIMEOUT, timeout_seconds);
    curl_easy_setopt(curl_, CURLOPT_CONNECTTIMEOUT, CONNECT_TIMEOUT);
    curl_easy_setopt(curl_, CURLOPT_SSL_VERIFYPEER, 0L);  // Disable SSL verification (self-signed cert)
    curl_easy_setopt(curl_, CURLOPT_SSL_VERIFYHOST, 0L);
    curl_easy_setopt(curl_, CURLOPT_FOLLOWLOCATION, 1L);  // Follow redirects

    // Execute request
    CURLcode res = curl_easy_perform(curl_);

    // Calculate response time
    auto end_time = std::chrono::steady_clock::now();
    result.response_time_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        end_time - start_time
    ).count();

    // Get HTTP status code
    long http_code = 0;
    curl_easy_getinfo(curl_, CURLINFO_RESPONSE_CODE, &http_code);
    result.status_code = static_cast<int>(http_code);

    // Cleanup
    curl_slist_free_all(headers);

    // Check for errors
    if (res != CURLE_OK) {
        // A sleeping Fire TV closes 8080 entirely, so this is a socket-level
        // failure with no HTTP status rather than an error response. Wake it
        // and send the command once more - that is what the caller meant by
        // pressing a button on a sleeping device. Commands used to arrive only
        // over MQTT, where CommandHandler woke the device first; a REST caller
        // had no such path, so this recovers for every caller.
        // Only a refused connection means "host is up, port is shut", which is
        // exactly what a sleeping Fire TV looks like. A timeout means the host
        // is absent or wedged, and waking it cannot help - retrying there just
        // doubles the wait for every command sent to a device that is gone.
        bool asleep = (res == CURLE_COULDNT_CONNECT);
        if (asleep && allow_wake && !retrying_after_wake_) {
            std::cout << "[LightningClient] " << ip_address_
                      << " did not answer, waking and retrying once" << std::endl;
            if (wakeAndWait()) {
                retrying_after_wake_ = true;
                auto retried = executeGet(url, timeout_seconds, allow_wake, report_auth);
                retrying_after_wake_ = false;
                return retried;
            }
        }

        result.error = curl_easy_strerror(res);
        result.success = false;
        return result;
    }

    // Parse JSON response if available
    if (!response_body.empty()) {
        result.response_body = parseJsonResponse(response_body);
    }

    result.success = (http_code >= 200 && http_code < 300);
    if (report_auth) reportAuthResult(result, token_sent);
    return result;
}

bool LightningClient::wakeAndWait() {
    if (!wakeDevice()) return false;

    // Waking takes a couple of seconds. Polling rather than sleeping a fixed
    // time keeps the cost near zero for a device that was already warm.
    for (int attempt = 0; attempt < 6; ++attempt) {
        std::this_thread::sleep_for(std::chrono::milliseconds(700));
        if (isLightningApiAvailable()) {
            std::cout << "[LightningClient] " << ip_address_ << " awake after "
                      << ((attempt + 1) * 700) << "ms" << std::endl;
            return true;
        }
    }

    std::cerr << "[LightningClient] " << ip_address_ << " did not wake" << std::endl;
    return false;
}

CommandResult LightningClient::executePost(const std::string& url,
                                             const std::string& json_body,
                                             long timeout_seconds,
                                             bool include_token,
                                             bool allow_wake) {
    CommandResult result;
    auto start_time = std::chrono::steady_clock::now();

    if (!curl_) {
        result.error = "CURL not initialized";
        return result;
    }

    std::string response_body;
    const std::string token_sent = include_token ? client_token_ : std::string();
    struct curl_slist* headers = buildHeaders(include_token);

    // Configure CURL
    curl_easy_reset(curl_);
    curl_easy_setopt(curl_, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl_, CURLOPT_POST, 1L);
    curl_easy_setopt(curl_, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl_, CURLOPT_WRITEFUNCTION, WriteCallback);
    curl_easy_setopt(curl_, CURLOPT_WRITEDATA, &response_body);
    curl_easy_setopt(curl_, CURLOPT_TIMEOUT, timeout_seconds);
    curl_easy_setopt(curl_, CURLOPT_CONNECTTIMEOUT, CONNECT_TIMEOUT);
    curl_easy_setopt(curl_, CURLOPT_SSL_VERIFYPEER, 0L);  // Disable SSL verification (self-signed cert)
    curl_easy_setopt(curl_, CURLOPT_SSL_VERIFYHOST, 0L);
    curl_easy_setopt(curl_, CURLOPT_FOLLOWLOCATION, 1L);  // Follow redirects

    // Set POST data if provided
    if (!json_body.empty()) {
        curl_easy_setopt(curl_, CURLOPT_POSTFIELDS, json_body.c_str());
    } else {
        curl_easy_setopt(curl_, CURLOPT_POSTFIELDSIZE, 0L);
    }

    // Execute request
    CURLcode res = curl_easy_perform(curl_);

    // Calculate response time
    auto end_time = std::chrono::steady_clock::now();
    result.response_time_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        end_time - start_time
    ).count();

    // Get HTTP status code
    long http_code = 0;
    curl_easy_getinfo(curl_, CURLINFO_RESPONSE_CODE, &http_code);
    result.status_code = static_cast<int>(http_code);

    // Cleanup
    curl_slist_free_all(headers);

    // Check for errors
    if (res != CURLE_OK) {
        // A sleeping Fire TV closes 8080 entirely, so this is a socket-level
        // failure with no HTTP status rather than an error response. Wake it
        // and send the command once more - that is what the caller meant by
        // pressing a button on a sleeping device. Commands used to arrive only
        // over MQTT, where CommandHandler woke the device first; a REST caller
        // had no such path, so this recovers for every caller.
        // Only a refused connection means "host is up, port is shut", which is
        // exactly what a sleeping Fire TV looks like. A timeout means the host
        // is absent or wedged, and waking it cannot help - retrying there just
        // doubles the wait for every command sent to a device that is gone.
        bool asleep = (res == CURLE_COULDNT_CONNECT);
        if (asleep && allow_wake && !retrying_after_wake_) {
            std::cout << "[LightningClient] " << ip_address_
                      << " did not answer, waking and retrying once" << std::endl;
            if (wakeAndWait()) {
                retrying_after_wake_ = true;
                auto retried = executePost(url, json_body, timeout_seconds, include_token, allow_wake);
                retrying_after_wake_ = false;
                return retried;
            }
        }

        result.error = curl_easy_strerror(res);
        result.success = false;
        return result;
    }

    // Parse JSON response if available
    if (!response_body.empty()) {
        result.response_body = parseJsonResponse(response_body);
    }

    result.success = (http_code >= 200 && http_code < 300);
    reportAuthResult(result, token_sent);
    return result;
}

Json::Value LightningClient::parseJsonResponse(const std::string& body) {
    Json::Value root;
    Json::CharReaderBuilder reader;
    std::string errors;

    std::istringstream stream(body);
    if (!Json::parseFromStream(reader, stream, &root, &errors)) {
        std::cerr << "[LightningClient] JSON parse error: " << errors << std::endl;
    }

    return root;
}

} // namespace hms_firetv
