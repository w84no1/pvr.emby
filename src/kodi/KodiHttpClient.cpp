#include "kodi/KodiHttpClient.h"

#include "core/TimeUtils.h"

#include <array>
#include <cstdlib>
#ifndef _WIN32
#include <sys/types.h>
#endif
#include <kodi/Filesystem.h>

namespace emby {

namespace {

int ParseHttpStatusCode(const std::string& responseProtocol) {
  // Expected format: "HTTP/1.1 200 OK" or "HTTP/2 401"
  const std::size_t spacePos = responseProtocol.find(' ');
  if (spacePos == std::string::npos) {
    return 0;
  }
  std::size_t codeStart = spacePos + 1;
  while (codeStart < responseProtocol.size() && responseProtocol[codeStart] == ' ') {
    ++codeStart;
  }
  if (codeStart >= responseProtocol.size()) {
    return 0;
  }
  return std::atoi(responseProtocol.c_str() + codeStart);
}

} // namespace

KodiHttpClient::KodiHttpClient(ILogger& logger) : m_logger(logger) {}

HttpResponse KodiHttpClient::Send(const HttpRequest& request) {
  HttpResponse response;
  if (request.url.empty()) {
    response.errorMessage = "Empty URL";
    return response;
  }

  kodi::vfs::CFile file;
  if (!file.CURLCreate(request.url)) {
    response.errorMessage = "CURLCreate failed";
    m_logger.Debug("CURLCreate failed for " + request.url);
    return response;
  }

  for (const auto& [name, value] : request.headers) {
    file.CURLAddOption(ADDON_CURL_OPTION_HEADER, name, value);
  }

  if (request.timeoutSeconds > 0) {
    file.CURLAddOption(ADDON_CURL_OPTION_PROTOCOL, "connection-timeout",
                       std::to_string(request.timeoutSeconds));
  }

  if (!request.verifySsl) {
    file.CURLAddOption(ADDON_CURL_OPTION_PROTOCOL, "verifypeer", "false");
  }

  if (request.method == "POST") {
    if (!request.body.empty()) {
      file.CURLAddOption(ADDON_CURL_OPTION_PROTOCOL, "postdata", Base64Encode(request.body));
    } else {
      file.CURLAddOption(ADDON_CURL_OPTION_PROTOCOL, "customrequest", "POST");
    }
  } else if (request.method != "GET" && !request.method.empty()) {
    file.CURLAddOption(ADDON_CURL_OPTION_PROTOCOL, "customrequest", request.method);
  }

  if (!file.CURLOpen(ADDON_READ_NO_CACHE | ADDON_READ_TRUNCATED)) {
    const std::string proto = file.GetPropertyValue(ADDON_FILE_PROPERTY_RESPONSE_PROTOCOL, "");
    response.statusCode = ParseHttpStatusCode(proto);
    response.errorMessage = proto.empty() ? "CURLOpen failed" : proto;
    m_logger.Debug("HTTP " + request.method + " " + request.url + " failed: " +
                   response.errorMessage);
    file.Close();
    return response;
  }

  const std::string proto = file.GetPropertyValue(ADDON_FILE_PROPERTY_RESPONSE_PROTOCOL, "");
  response.statusCode = ParseHttpStatusCode(proto);
  if (response.statusCode == 0) {
    response.statusCode = 200;
  }

  std::array<char, 16384> buffer{};
  while (true) {
    const ssize_t bytesRead = file.Read(buffer.data(), buffer.size());
    if (bytesRead <= 0) {
      break;
    }
    response.body.append(buffer.data(), static_cast<std::size_t>(bytesRead));
  }

  file.Close();
  return response;
}

} // namespace emby
