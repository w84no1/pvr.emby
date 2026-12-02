#pragma once

#include <map>
#include <string>

namespace emby {

struct HttpRequest {
  std::string method = "GET";
  std::string url;
  std::map<std::string, std::string> headers;
  std::string body;
  int timeoutSeconds = 15;
  bool verifySsl = true;
};

struct HttpResponse {
  int statusCode = 0; // 0 indicates transport/connection failure
  std::string body;
  std::string errorMessage;

  bool IsSuccess() const { return statusCode >= 200 && statusCode < 300; }
};

class IHttpClient {
public:
  virtual ~IHttpClient() = default;
  virtual HttpResponse Send(const HttpRequest& request) = 0;
};

} // namespace emby
