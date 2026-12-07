#pragma once

#include <WiFiClientSecure.h>

extern const uint8_t OnlineCertificateBundle[] asm("_binary_x509_crt_bundle_start");

class OnlineTlsClient : public WiFiClientSecure {
public:
    OnlineTlsClient() {
        // Arduino rebuilds a shared CA index whenever setCACertBundle is called.
        static const bool installed = [this] {
            setCACertBundle(OnlineCertificateBundle);
            return true;
        }();
        _use_ca_bundle = installed;
    }
};
