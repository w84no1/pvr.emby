#pragma once

#include "core/IHttpClient.h"

#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

namespace emby::testing {

class MockHttpClient : public IHttpClient {
public:
  using Handler = std::function<HttpResponse(const HttpRequest&)>;

  void SetDefaultHandler(Handler handler) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_defaultHandler = std::move(handler);
  }

  void EnqueueResponse(HttpResponse resp) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_queue.push_back(std::move(resp));
  }

  HttpResponse Send(const HttpRequest& request) override {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_recorded.push_back(request);
    if (!m_queue.empty()) {
      HttpResponse resp = std::move(m_queue.front());
      m_queue.pop_front();
      return resp;
    }
    if (m_defaultHandler) {
      return m_defaultHandler(request);
    }
    return HttpResponse{404, "", "No mock handler configured"};
  }

  std::vector<HttpRequest> RecordedRequests() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_recorded;
  }

  void ClearRecorded() {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_recorded.clear();
  }

private:
  mutable std::mutex m_mutex;
  std::vector<HttpRequest> m_recorded;
  std::deque<HttpResponse> m_queue;
  Handler m_defaultHandler;
};

} // namespace emby::testing
