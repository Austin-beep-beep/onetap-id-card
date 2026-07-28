// ============================================================================
//  secrets.example.h  —  TEMPLATE. Copy to secrets.h and fill in your own values.
//
//      cp include/secrets.example.h include/secrets.h
//      then edit include/secrets.h
//
//  secrets.h is intentionally NOT committed (see .gitignore) and is NOT required
//  to build: main.cpp guards the include with __has_include, so without it the
//  firmware compiles fine and the WiFi / OTA screen simply reports
//  "not configured".
//
//  ⚠ MOST PEOPLE DO NOT NEED THIS FILE. The normal way to get the badge onto a
//  network is on the badge itself:
//
//      Menu > Tools > Wi-Fi Setup > RIGHT
//
//  That starts a setup hotspot, shows a QR code to join it, and opens a page on
//  your phone where you pick your network and type its password. Credentials are
//  stored on the badge (NVS) and survive reflashing.
//
//  This file only exists as a developer shortcut, so a freshly-flashed badge can
//  come up already on a known network without going through setup. Credentials in
//  NVS always take priority over anything defined here.
// ============================================================================
#pragma once

#define WIFI_SSID  "your-network-name"
#define WIFI_PASS  "your-network-password"

// Optional: OTA password. Leave empty for no password (fine on a home LAN).
#define OTA_PASS   ""

// Optional: hostname the badge advertises for OTA / mDNS.
#define OTA_HOST   "onetap-labsid"
