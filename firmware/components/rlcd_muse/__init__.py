from pathlib import Path

import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.components.esp32 import (
    add_extra_build_file,
    add_idf_sdkconfig_option,
    include_builtin_idf_component,
    request_bluetooth,
    request_software_coexistence,
)
from esphome.git import NEVER_REFRESH, clone_or_update

DEPENDENCIES = ["esp32"]

SDK_REPO = "https://github.com/facebookincubator/muse-gadget-sdk.git"
SDK_REV = "9375b45988fd8ddf3cf4eaae10ed5a9f402599a8"

CONFIG_SCHEMA = cv.Schema({})

# ESPHome builds the selected SDK sources inside its IDF app. Keep the board,
# Wi-Fi, update and console implementations in WebClock.
SDK_FILES = {
    "protocols": "mgcommands.h",
    "esp32/components/muse_gadget_ble": (
        "*.h include/*.h haptics/*.h smp/*.h seal/*.h haptics/mg_haptics.c "
        "haptics/mg_haptic_test.c mg_ble.c mg_linkpol.c mg_link_close.c mg_link_answer.c mg_voice.c "
        "mg_proto.c mg_codec.c mg_route.c mg_queue.c mg_play.c mg_chain.c mg_resample.c "
        "mg_token_proof.c mg_unlock.c mg_ui.c mg_lct.c mg_lct_fmt.c mg_session.c"
    ),
    "esp32/components/muse_vstream": "include/*.h muse_vstream.c",
    "esp32/components/log_tee": "include/*.h log_tee.c",
    "esp32/components/secure_random": "include/*.h secure_random.c",
    "esp32/components/muse_restart": (
        "include/*.h muse_retained.h muse_stack.c muse_bootguard.c"
    ),
    "esp32/components/muse": (
        "*.h muse_subs_core.c muse_chat.c muse_chat_session.cpp muse_account_api.c "
        "muse_chat_text.c muse_options.c muse_options_json.c muse_text.c muse_review.c"
    ),
    "esp32/components/noise_core": "include/xplat/noise/core/*.h src/*.h src/*.cpp",
    "esp32/components/noise_device_key_auth": (
        "include/*.h noise_device_key_auth.c noise_device_key_handshake.cpp noise_device_key_time.c"
    ),
    "esp32/components/network_proxy": "include/*.h",
    "esp32/components/minimp3": "include/*.h src/minimp3.c",
    "esp32/main": "vm_api.c vm_api.h vm_connect.h",
    "xplat/libsbc": "include/*.h src/*.h src/bits.c src/sbc.c",
    "xplat/liblc3": "include/*.h src/*.h src/*.c LICENSE",
    "xplat/mg_device_session": "include/*.h src/*.h src/mg_session_seal.c src/mg_device_session.c",
    "xplat/mg_link_setup": "include/*.h src/*.h src/mg_link_setup.c src/mg_token_proof.c src/mgls_util.c src/crypto/mgls_crypto_psa.c",
}

async def to_code(config):
    cg.add_define("USE_WEBCLOCK_MUSE")
    include_builtin_idf_component("bt")
    include_builtin_idf_component("esp_coex")
    request_bluetooth()
    request_software_coexistence()
    for key, value in {
        "CONFIG_BT_NIMBLE_ENABLED": True,
        "CONFIG_BT_NIMBLE_MAX_CONNECTIONS": 1,
        "CONFIG_BT_NIMBLE_ATT_PREFERRED_MTU": 247,
        "CONFIG_BT_NIMBLE_HOST_TASK_STACK_SIZE": 8192,
        "CONFIG_BT_NIMBLE_ROLE_CENTRAL": True,
        "CONFIG_BT_NIMBLE_GATT_CLIENT": True,
        "CONFIG_BT_NIMBLE_MEM_ALLOC_MODE_EXTERNAL": True,
    }.items():
        add_idf_sdkconfig_option(key, value)

    sdk, _ = clone_or_update(url=SDK_REPO, ref=SDK_REV, refresh=NEVER_REFRESH, domain="rlcd_muse")
    destination = Path("components/rlcd_muse_sdk")
    local = Path(__file__).parent
    add_extra_build_file((destination / "CMakeLists.txt").as_posix(), local / "idf" / "CMakeLists.txt")
    add_extra_build_file((destination / "transport.c").as_posix(), local / "idf" / "transport.c")
    add_extra_build_file((destination / "chat_tls_gate.h").as_posix(), local / "idf" / "chat_tls_gate.h")
    add_extra_build_file((destination / "link_setup_esp32.c").as_posix(), local / "idf" / "link_setup_esp32.c")
    add_extra_build_file((destination / "muse_psram.lf").as_posix(), local / "idf" / "muse_psram.lf")
    add_extra_build_file((destination / "muse_transport.h").as_posix(), local / "muse_transport.h")
    add_extra_build_file("muse-sdk.LICENSE", sdk / "LICENSE")
    for folder, patterns in SDK_FILES.items():
        for pattern in patterns.split():
            for source in sorted((sdk / folder).glob(pattern)):
                add_extra_build_file((destination / source.relative_to(sdk)).as_posix(), source)
