import esphome.codegen as cg
from esphome.components import microphone
import esphome.config_validation as cv
from esphome.const import CONF_ID

from . import CONF_DUPLEX_ID, DuplexAudio, mono_pcm, rlcd_audio_ns

DEPENDENCIES = ["rlcd_audio"]

RlcdMicrophone = rlcd_audio_ns.class_("RlcdMicrophone", microphone.Microphone, cg.Component)

CONFIG_SCHEMA = cv.All(
    microphone.MICROPHONE_SCHEMA.extend({
        cv.GenerateID(): cv.declare_id(RlcdMicrophone),
        cv.Required(CONF_DUPLEX_ID): cv.use_id(DuplexAudio),
    }).extend(cv.COMPONENT_SCHEMA),
    mono_pcm,
)


async def to_code(config):
    duplex = await cg.get_variable(config[CONF_DUPLEX_ID])
    var = cg.new_Pvariable(config[CONF_ID], duplex)
    await cg.register_component(var, config)
    await microphone.register_microphone(var, config)
    cg.add(duplex.set_microphone(var))
