import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.components import sensor
from esphome.const import CONF_KEY
from . import CONF_WX_FEED_ID, KEY, WxFeed

CONFIG_SCHEMA = sensor.sensor_schema().extend(
    {
        cv.GenerateID(CONF_WX_FEED_ID): cv.use_id(WxFeed),
        cv.Required(CONF_KEY): KEY,
    }
)


async def to_code(config):
    hub = await cg.get_variable(config[CONF_WX_FEED_ID])
    var = await sensor.new_sensor(config)
    cg.add(hub.add_sensor(config[CONF_KEY], var))
