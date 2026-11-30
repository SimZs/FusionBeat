#pragma once

#include "esp_http_client.h"
#include "lwip/netdb.h"

namespace net {

// One HTTP origin, including its retries. Start a new list on a redirect.
class RadioServerAddresses {
public:
    RadioServerAddresses() = default;
    RadioServerAddresses(const RadioServerAddresses&) = delete;
    RadioServerAddresses& operator=(const RadioServerAddresses&) = delete;
    ~RadioServerAddresses();
    esp_err_t open(esp_http_client_handle_t client);
    bool hasAlternative() const { return remaining_ != nullptr; }
    int lookupError() const { return lookup_error_; }
    int resolve(const char* host, const char* service, const addrinfo* hints, addrinfo** result);

private:
    addrinfo* remaining_ = nullptr;
    int lookup_error_ = 0;
};

} // namespace net
