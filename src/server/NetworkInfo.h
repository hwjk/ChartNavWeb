#pragma once

#include <string>
#include <vector>

namespace chartnav {

// Non-loopback IPv4 addresses of this machine, private ranges first, so the
// menu/log can tell the user which URL to open on a phone.
std::vector<std::string> localIPv4Addresses();

}  // namespace chartnav