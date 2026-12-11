import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.components import binary_sensor
from esphome.const import DEVICE_CLASS_BATTERY, ENTITY_CATEGORY_DIAGNOSTIC
from . import CONF_DAVIS_ISS_ID, DavisISSComponent

CONF_ISS_BATTERY = "iss_battery_low"
CONF_WIND_BATTERY = "wind_battery_low"

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(CONF_DAVIS_ISS_ID): cv.use_id(DavisISSComponent),
        cv.Optional(CONF_ISS_BATTERY): binary_sensor.binary_sensor_schema(
            device_class=DEVICE_CLASS_BATTERY, entity_category=ENTITY_CATEGORY_DIAGNOSTIC),
        cv.Optional(CONF_WIND_BATTERY): binary_sensor.binary_sensor_schema(
            device_class=DEVICE_CLASS_BATTERY, entity_category=ENTITY_CATEGORY_DIAGNOSTIC),
    }
)


async def to_code(config):
    hub = await cg.get_variable(config[CONF_DAVIS_ISS_ID])
    if CONF_ISS_BATTERY in config:
        cg.add(hub.set_iss_battery_sensor(await binary_sensor.new_binary_sensor(config[CONF_ISS_BATTERY])))
    if CONF_WIND_BATTERY in config:
        cg.add(hub.set_wind_battery_sensor(await binary_sensor.new_binary_sensor(config[CONF_WIND_BATTERY])))
