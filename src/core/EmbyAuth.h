#pragma once

#include "core/EmbyConfig.h"
#include "core/EmbyModels.h"
#include "core/IHttpClient.h"
#include "core/ILogger.h"

#include <map>
#include <mutex>
#include <optional>
#include <string>

namespace emby {

enum class AuthResult {
  Ok,
  InvalidCredentials,
  NetworkError,
  ParseError
};

class EmbyAuth {
public:
  EmbyAuth(const EmbyConfig& config, IHttpClient& http, ILogger& logger);

  AuthResult Authenticate(std::string* outError = nullptr);
  std::optional<EmbyAuthSession> GetSession() const;
  void InvalidateSession();

  std::string BuildAuthorizationHeaderValue() const;
  std::map<std::string, std::string> BuildAuthHeaders() const;

  const std::string& GetNormalizedBaseUrl() const { return m_baseUrl; }

private:
  EmbyConfig m_config;
  std::string m_baseUrl;
  IHttpClient& m_http;
  ILogger& m_logger;

  mutable std::mutex m_mutex;
  std::optional<EmbyAuthSession> m_session;
};

} // namespace emby
