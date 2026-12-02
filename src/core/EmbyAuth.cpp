#include "core/EmbyAuth.h"

#include <nlohmann/json.hpp>

namespace emby {

namespace {

std::string EscapeAuthParam(const std::string& val) {
  std::string out;
  out.reserve(val.size());
  for (char c : val) {
    if (c == '"' || c == '\\') {
      out.push_back('\\');
    }
    out.push_back(c);
  }
  return out;
}

} // namespace

EmbyAuth::EmbyAuth(const EmbyConfig& config, IHttpClient& http, ILogger& logger)
    : m_config(config),
      m_baseUrl(NormalizeBaseUrl(config.serverUrl)),
      m_http(http),
      m_logger(logger) {}

std::string EmbyAuth::BuildAuthorizationHeaderValue() const {
  std::string header = "Emby Client=\"Kodi PVR Emby\", Device=\"" +
                       EscapeAuthParam(m_config.deviceName) + "\", DeviceId=\"" +
                       EscapeAuthParam(m_config.deviceId) + "\", Version=\"" +
                       EscapeAuthParam(m_config.clientVersion) + "\"";
  std::lock_guard<std::mutex> lock(m_mutex);
  if (m_session && !m_session->userId.empty()) {
    header += ", UserId=\"" + EscapeAuthParam(m_session->userId) + "\"";
  }
  return header;
}

std::map<std::string, std::string> EmbyAuth::BuildAuthHeaders() const {
  std::map<std::string, std::string> headers;
  headers["Accept"] = "application/json";
  headers["X-Emby-Authorization"] = BuildAuthorizationHeaderValue();
  std::lock_guard<std::mutex> lock(m_mutex);
  if (m_session && !m_session->accessToken.empty()) {
    headers["X-Emby-Token"] = m_session->accessToken;
  }
  return headers;
}

AuthResult EmbyAuth::Authenticate(std::string* outError) {
  if (m_baseUrl.empty() || m_config.username.empty()) {
    if (outError) {
      *outError = "Missing Emby Server URL or username";
    }
    return AuthResult::InvalidCredentials;
  }

  nlohmann::json payload = {
      {"Username", m_config.username},
      {"Pw", m_config.password},
  };

  HttpRequest req;
  req.method = "POST";
  req.url = BuildApiUrl(m_baseUrl, "/Users/AuthenticateByName");
  req.headers["Content-Type"] = "application/json";
  req.headers["Accept"] = "application/json";
  req.headers["X-Emby-Authorization"] =
      "Emby Client=\"Kodi PVR Emby\", Device=\"" + EscapeAuthParam(m_config.deviceName) +
      "\", DeviceId=\"" + EscapeAuthParam(m_config.deviceId) + "\", Version=\"" +
      EscapeAuthParam(m_config.clientVersion) + "\"";
  req.body = payload.dump();
  req.timeoutSeconds = m_config.connectTimeoutSec;
  req.verifySsl = m_config.verifySsl;

  m_logger.Debug("Authenticating with Emby user '" + m_config.username + "' at " + req.url);
  const HttpResponse resp = m_http.Send(req);

  if (resp.statusCode == 0) {
    const std::string err = resp.errorMessage.empty() ? "Connection failed" : resp.errorMessage;
    m_logger.Warning("Emby auth network error: " + err);
    if (outError) {
      *outError = err;
    }
    return AuthResult::NetworkError;
  }

  if (resp.statusCode == 401 || resp.statusCode == 403) {
    m_logger.Warning("Emby auth rejected credentials (HTTP " + std::to_string(resp.statusCode) + ")");
    InvalidateSession();
    if (outError) {
      *outError = "Invalid username or password";
    }
    return AuthResult::InvalidCredentials;
  }

  if (!resp.IsSuccess()) {
    const std::string err = "HTTP " + std::to_string(resp.statusCode);
    m_logger.Warning("Emby auth failed: " + err);
    if (outError) {
      *outError = err;
    }
    return AuthResult::NetworkError;
  }

  try {
    const auto json = nlohmann::json::parse(resp.body);
    if (!json.is_object() || !json.contains("AccessToken") || !json.contains("User") ||
        !json["User"].is_object()) {
      if (outError) {
        *outError = "Unexpected authentication response format";
      }
      return AuthResult::ParseError;
    }

    EmbyAuthSession session;
    session.accessToken = json.value("AccessToken", "");
    session.serverId = json.value("ServerId", "");
    session.userId = json["User"].value("Id", "");
    session.userName = json["User"].value("Name", m_config.username);

    if (session.accessToken.empty() || session.userId.empty()) {
      if (outError) {
        *outError = "Missing AccessToken or User.Id in auth response";
      }
      return AuthResult::ParseError;
    }

    {
      std::lock_guard<std::mutex> lock(m_mutex);
      m_session = session;
    }
    m_logger.Info("Authenticated to Emby as '" + session.userName + "'");
    return AuthResult::Ok;
  } catch (const nlohmann::json::exception& ex) {
    m_logger.Error(std::string("Failed to parse Emby auth JSON: ") + ex.what());
    if (outError) {
      *outError = ex.what();
    }
    return AuthResult::ParseError;
  }
}

std::optional<EmbyAuthSession> EmbyAuth::GetSession() const {
  std::lock_guard<std::mutex> lock(m_mutex);
  return m_session;
}

void EmbyAuth::InvalidateSession() {
  std::lock_guard<std::mutex> lock(m_mutex);
  m_session.reset();
}

} // namespace emby
