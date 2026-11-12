#pragma once

#include <stddef.h>
#include <string.h>

// The string half of the cross-origin guard, kept free of Arduino headers so `make test`
// can reach it.
//
// **Origin alone proves nothing.** Both Origin and Host come from the browser, so comparing
// them to each other compares two values an attacker controls. A page on the public
// internet whose DNS answer is re-pointed at this device (DNS rebinding) sends a matching
// pair for its own name, and the unauthenticated light controls are behind that guard.
// What has to be checked first is that the *target* is a name this device answers to.
namespace http {

inline char lowerAscii(char c) {
  return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
}

// The authority, stopping at a port or a path.
inline size_t authorityLen(const char *s) {
  size_t n = 0;
  while (s[n] != '\0' && s[n] != ':' && s[n] != '/') {
    n++;
  }
  return n;
}

inline bool equalsIgnoreCase(const char *a, size_t aLen, const char *b) {
  if (b == nullptr) {
    return false;
  }
  size_t i = 0;
  for (; i < aLen && b[i] != '\0'; i++) {
    if (lowerAscii(a[i]) != lowerAscii(b[i])) {
      return false;
    }
  }
  return i == aLen && b[i] == '\0';
}

// Zones no one can register in public DNS, so no rebinding page owns <hostname>.<zone>; routers
// put their DHCP names in them. fritz.box is not here: .box is a public TLD.
constexpr const char *kLocalZones[] = {"local", "lan", "home", "home.arpa", "internal", "localdomain"};

// Hostnames are case-insensitive; a port is not part of the name. The device is reached by its
// mDNS name, its address, or its name in one of the zones above.
inline bool hostIsOurs(const char *host, const char *hostname, const char *ip) {
  if (host == nullptr || hostname == nullptr) {
    return false;
  }
  size_t n = authorityLen(host);
  if (n > 0 && host[n - 1] == '.') {
    n--;  // a fully qualified name may end in the root's dot
  }
  if (n == 0) {
    return false;
  }
  if (equalsIgnoreCase(host, n, hostname) || equalsIgnoreCase(host, n, ip)) {
    return true;
  }
  const size_t hn = strlen(hostname);
  if (hn == 0 || n <= hn + 1 || host[hn] != '.' || !equalsIgnoreCase(host, hn, hostname)) {
    return false;
  }
  for (const char *zone : kLocalZones) {
    if (equalsIgnoreCase(host + hn + 1, n - hn - 1, zone)) {
      return true;
    }
  }
  return false;
}

// The Origin's authority must be the Host. The second check, never the only one.
inline bool originMatchesHost(const char *origin, const char *host) {
  if (origin == nullptr || host == nullptr) {
    return false;
  }
  const char *slashes = strstr(origin, "//");
  const char *authority = slashes != nullptr ? slashes + 2 : origin;
  return strcmp(authority, host) == 0;
}

}   // namespace http
