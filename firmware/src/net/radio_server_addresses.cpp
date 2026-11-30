#include "net/radio_server_addresses.h"

namespace {
thread_local net::RadioServerAddresses* radio_addresses = nullptr;
}

// Called by ESP-TLS on the connecting task. Other clients use ordinary lwIP
// resolution. ESP-TLS still receives the original hostname for SNI and
// certificate verification, and the HTTP client keeps its original Host.
extern "C" int fusionbeat_tls_getaddrinfo(const char* host, const char* service,
                                          const addrinfo* hints, addrinfo** result) {
    if (radio_addresses) return radio_addresses->resolve(host, service, hints, result);
    return lwip_getaddrinfo(host, service, hints, result);
}

namespace net {

RadioServerAddresses::~RadioServerAddresses() {
    if (remaining_) lwip_freeaddrinfo(remaining_);
}

esp_err_t RadioServerAddresses::open(esp_http_client_handle_t client) {
    radio_addresses = this;
    const esp_err_t status = esp_http_client_open(client, 0);
    radio_addresses = nullptr;
    if (status != ESP_ERR_HTTP_CONNECT && remaining_) {
        lwip_freeaddrinfo(remaining_);
        remaining_ = nullptr;
    }
    return status;
}

int RadioServerAddresses::resolve(const char* host, const char* service,
                                  const addrinfo* hints, addrinfo** result) {
    if (!remaining_) {
        lookup_error_ = lwip_getaddrinfo(host, service, hints, &remaining_);
        if (lookup_error_ != 0 || !remaining_) {
            *result = nullptr;
            if (!lookup_error_) lookup_error_ = EAI_NONAME;
            return lookup_error_;
        }
    }
    *result = remaining_;
    remaining_ = remaining_->ai_next;
    (*result)->ai_next = nullptr; // ESP-TLS owns and frees this one address.
    return 0;
}

} // namespace net
