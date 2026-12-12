#pragma once

#include <openssl/x509v3.h>
#include <string>
#include <string_view>
#include <vector>

namespace realm::network {

inline std::string_view match_client_identity(
    X509* certificate, const std::vector<std::string>& identities) {
    if (!certificate) return {};
    for (const auto& identity : identities) {
        if (X509_check_host(
                certificate,
                identity.c_str(),
                identity.size(),
                X509_CHECK_FLAG_NEVER_CHECK_SUBJECT |
                    X509_CHECK_FLAG_NO_WILDCARDS,
                nullptr) == 1)
            return identity;
    }
    return {};
}

}
