"""PlatformIO pre-build script: lets the firmware adjust the ESP32 Bluetooth controller's
configuration before NimBLE-Arduino starts it.

NimBLE-Arduino builds esp_bt_controller_config_t inside NimBLEDevice::init() and starts the
controller at once, so fields such as ble_sca (the sleep clock accuracy a connection request
declares) and ble_chan_ass_en (channel assessment) cannot be set from outside. This script adds a
weak hook, nimble_cpp_controller_config(), called just before esp_bt_controller_init(); src/mesh.cpp
defines it. The patch is idempotent and applied to this environment's copy of the library only.
"""

import os

Import("env")  # noqa: F821  (PlatformIO injects it)

MARK = "casambi-controller: controller config hook"
WEAK = (
    "\n// " + MARK + "\n"
    "#if defined(ESP_PLATFORM) && defined(CONFIG_IDF_TARGET_ESP32)\n"
    'extern "C" __attribute__((weak)) void nimble_cpp_controller_config(esp_bt_controller_config_t*) {}\n'
    "#endif\n\n"
)
ANCHOR_FN = "bool NimBLEDevice::init(const std::string& deviceName) {"
ANCHOR_CFG = "        bt_cfg.ble_max_conn = CONFIG_BT_NIMBLE_MAX_CONNECTIONS;\n"
CALL = "        nimble_cpp_controller_config(&bt_cfg);  // " + MARK + "\n"


def patch():
    path = os.path.join(env.subst("$PROJECT_LIBDEPS_DIR"), env.subst("$PIOENV"), "NimBLE-Arduino", "src",
                        "NimBLEDevice.cpp")
    if not os.path.isfile(path):
        print("nimble_controller_hook: %s not installed yet; build again to apply the hook" % path)
        return
    with open(path, encoding="utf-8") as f:
        text = f.read()
    if MARK in text:
        return
    if text.count(ANCHOR_FN) != 1 or text.count(ANCHOR_CFG) != 1:
        raise SystemExit("nimble_controller_hook: NimBLEDevice.cpp changed; re-check the anchors")
    text = text.replace(ANCHOR_FN, WEAK + ANCHOR_FN, 1).replace(ANCHOR_CFG, ANCHOR_CFG + CALL, 1)
    with open(path, "w", encoding="utf-8") as f:
        f.write(text)
    print("nimble_controller_hook: patched " + path)


patch()
