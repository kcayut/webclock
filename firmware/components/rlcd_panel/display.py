"""Use the pinned ST7305 driver for setup, rendering and SPI configuration."""

import esphome.codegen as cg
import esphome.config_validation as cv
from esphome import pins
from esphome.components import display, spi
from esphome.components.st7305_rlcd import display as st7305
from esphome.const import CONF_DC_PIN, CONF_ID, CONF_MODEL, CONF_RESET_PIN, CONF_UPDATE_INTERVAL

DEPENDENCIES = ["spi"]
AUTO_LOAD = ["st7305_rlcd"]
Panel = cg.esphome_ns.namespace("rlcd_panel").class_("Panel", st7305.ST7305RLCD)

CONFIG_SCHEMA = display.FULL_DISPLAY_SCHEMA.extend({
    cv.GenerateID(): cv.declare_id(Panel),
    cv.Required(CONF_DC_PIN): pins.gpio_output_pin_schema,
    cv.Required(CONF_RESET_PIN): pins.gpio_output_pin_schema,
    cv.Required(CONF_MODEL): cv.enum({"WAVESHARE_400X300": st7305.MODELS["WAVESHARE_400X300"]}),
    cv.Optional("partial_updates", default=False): cv.boolean,
    cv.Optional(CONF_UPDATE_INTERVAL, default="never"): cv.update_interval,
}).extend(cv.COMPONENT_SCHEMA).extend(spi.spi_device_schema(cs_pin_required=True))


async def to_code(config):
    await st7305.to_code(config)
    panel = await cg.get_variable(config[CONF_ID])
    cg.add(panel.set_partial_updates(config["partial_updates"]))
