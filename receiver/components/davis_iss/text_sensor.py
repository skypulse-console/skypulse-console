import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.components import text_sensor
from esphome.const import ENTITY_CATEGORY_DIAGNOSTIC
from . import CONF_DAVIS_ISS_ID, DavisISSComponent

CONF_STATUS = "status"

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(CONF_DAVIS_ISS_ID): cv.use_id(DavisISSComponent),
        cv.Optional(CONF_STATUS): text_sensor.text_sensor_schema(
            icon="mdi:radio-tower", entity_category=ENTITY_CATEGORY_DIAGNOSTIC),
    }
)


async def to_code(config):
    hub = await cg.get_variable(config[CONF_DAVIS_ISS_ID])
    if CONF_STATUS in config:
        cg.add(hub.set_status_sensor(await text_sensor.new_text_sensor(config[CONF_STATUS])))
