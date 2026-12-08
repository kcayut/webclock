import esphome.codegen as cg
from esphome.components import audio
from esphome.components.esp32 import include_builtin_idf_component
import esphome.config_validation as cv
from esphome.const import CONF_ID

DEPENDENCIES = ["esp32"]

rlcd_audio_ns = cg.esphome_ns.namespace("rlcd_duplex")
DuplexAudio = rlcd_audio_ns.class_("DuplexAudio", cg.Component)
CONF_DUPLEX_ID = "duplex_id"

CONFIG_SCHEMA = cv.Schema({cv.GenerateID(): cv.declare_id(DuplexAudio)}).extend(cv.COMPONENT_SCHEMA)


def mono_pcm(config):
    audio.set_stream_limits(16, 16, 1, 1, 16000, 16000)(config)
    return config


async def to_code(config):
    include_builtin_idf_component("esp_driver_i2s")
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
