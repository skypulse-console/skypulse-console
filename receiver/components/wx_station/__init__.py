import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.components import number, select, sensor, text, text_sensor, time
from esphome.const import (
    CONF_ID,
    CONF_TIME_ID,
    DEVICE_CLASS_ATMOSPHERIC_PRESSURE,
    DEVICE_CLASS_PRECIPITATION,
    DEVICE_CLASS_TEMPERATURE,
    DEVICE_CLASS_WIND_SPEED,
    STATE_CLASS_MEASUREMENT,
    UNIT_CELSIUS,
    UNIT_DEGREES,
    UNIT_HECTOPASCAL,
)
from ..davis_iss import CONF_DAVIS_ISS_ID, DavisISSComponent

DEPENDENCIES = ["time", "network"]
AUTO_LOAD = ["sensor", "text_sensor"]

wx_ns = cg.esphome_ns.namespace("wx_station")
WxStation = wx_ns.class_("WxStation", cg.Component)

# Inputs: the receiver's own sensors
INPUTS = {
    "wind_speed": "set_wind_speed",
    "wind_direction": "set_wind_direction",
    "wind_gust": "set_wind_gust",
    "temperature": "set_temperature",
    "humidity": "set_humidity",
    "rain_total": "set_rain_total",
    "rain_rate": "set_rain_rate",
    "solar_radiation": "set_solar",
    "uv_index": "set_uv",
    "pressure": "set_pressure",  # station pressure in hPa (optional sensor)
}
# Upload accounts: (station ID text, key text) per service, in Service enum order
SERVICES = ["wunderground", "weathercloud", "wow", "pwsweather"]

OUTPUTS = {
    "dew_point": ("set_dew_point_sensor", sensor.sensor_schema(
        unit_of_measurement=UNIT_CELSIUS, accuracy_decimals=1,
        device_class=DEVICE_CLASS_TEMPERATURE, state_class=STATE_CLASS_MEASUREMENT)),
    "wind_average": ("set_wind_average_sensor", sensor.sensor_schema(
        unit_of_measurement="mph", accuracy_decimals=1,
        device_class=DEVICE_CLASS_WIND_SPEED, state_class=STATE_CLASS_MEASUREMENT)),
    "wind_direction_average": ("set_wind_direction_average_sensor", sensor.sensor_schema(
        unit_of_measurement=UNIT_DEGREES, accuracy_decimals=0, icon="mdi:compass-outline")),
    "rain_today": ("set_rain_today_sensor", sensor.sensor_schema(
        unit_of_measurement="mm", accuracy_decimals=1, device_class=DEVICE_CLASS_PRECIPITATION)),
    "rain_last_hour": ("set_rain_hour_sensor", sensor.sensor_schema(
        unit_of_measurement="mm", accuracy_decimals=1, device_class=DEVICE_CLASS_PRECIPITATION)),
    "temperature_high": ("set_temp_high_sensor", sensor.sensor_schema(
        unit_of_measurement=UNIT_CELSIUS, accuracy_decimals=1, device_class=DEVICE_CLASS_TEMPERATURE)),
    "temperature_low": ("set_temp_low_sensor", sensor.sensor_schema(
        unit_of_measurement=UNIT_CELSIUS, accuracy_decimals=1, device_class=DEVICE_CLASS_TEMPERATURE)),
    "gust_max": ("set_gust_max_sensor", sensor.sensor_schema(
        unit_of_measurement="mph", accuracy_decimals=0, device_class=DEVICE_CLASS_WIND_SPEED)),
    "sea_level_pressure": ("set_sea_level_pressure_sensor", sensor.sensor_schema(
        unit_of_measurement=UNIT_HECTOPASCAL, accuracy_decimals=1,
        device_class=DEVICE_CLASS_ATMOSPHERIC_PRESSURE, state_class=STATE_CLASS_MEASUREMENT)),
}
TEXT_OUTPUTS = {
    "gust_max_time": "set_gust_max_time_sensor",
    "upload_status": "set_upload_status_sensor",
}

CONFIG_SCHEMA = (
    cv.Schema(
        {
            cv.GenerateID(): cv.declare_id(WxStation),
            cv.GenerateID(CONF_TIME_ID): cv.use_id(time.RealTimeClock),
            cv.Optional(CONF_DAVIS_ISS_ID): cv.use_id(DavisISSComponent),
            cv.Optional("altitude"): cv.use_id(number.Number),
            cv.Optional("timezone"): cv.use_id(select.Select),
            cv.Optional("latitude"): cv.use_id(number.Number),
            cv.Optional("longitude"): cv.use_id(number.Number),
            cv.Optional("reception"): cv.use_id(sensor.Sensor),
            cv.Optional("reception_wind"): cv.use_id(sensor.Sensor),
            cv.Optional("broadcast_port", default=45120): cv.port,
            cv.Optional("licence"): cv.use_id(cg.esphome_ns.namespace("sp_licence").class_("Licence")),
            **{cv.Optional(k): cv.use_id(sensor.Sensor) for k in INPUTS},
            **{cv.Optional(f"{s}_id"): cv.use_id(text.Text) for s in SERVICES},
            **{cv.Optional(f"{s}_key"): cv.use_id(text.Text) for s in SERVICES},
            **{cv.Optional(k): schema for k, (_, schema) in OUTPUTS.items()},
            **{cv.Optional(k): text_sensor.text_sensor_schema() for k in TEXT_OUTPUTS},
        }
    ).extend(cv.COMPONENT_SCHEMA)
)


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    cg.add(var.set_time(await cg.get_variable(config[CONF_TIME_ID])))
    if CONF_DAVIS_ISS_ID in config:
        cg.add(var.set_radio(await cg.get_variable(config[CONF_DAVIS_ISS_ID])))
    if "altitude" in config:
        cg.add(var.set_altitude(await cg.get_variable(config["altitude"])))
    if "timezone" in config:
        cg.add(var.set_timezone(await cg.get_variable(config["timezone"])))
    cg.add(var.set_broadcast_port(config["broadcast_port"]))
    if "licence" in config:
        cg.add_define("USE_SP_LICENCE")
        cg.add(var.set_licence(await cg.get_variable(config["licence"])))
    if "latitude" in config and "longitude" in config:
        cg.add(var.set_location(await cg.get_variable(config["latitude"]), await cg.get_variable(config["longitude"])))
    if "reception" in config:
        rx_wind = await cg.get_variable(config["reception_wind"]) if "reception_wind" in config else cg.nullptr
        cg.add(var.set_reception(await cg.get_variable(config["reception"]), rx_wind))
    for key, setter in INPUTS.items():
        if key in config:
            cg.add(getattr(var, setter)(await cg.get_variable(config[key])))
    for i, svc in enumerate(SERVICES):
        if f"{svc}_id" in config and f"{svc}_key" in config:
            cg.add(var.set_credentials(
                i, await cg.get_variable(config[f"{svc}_id"]), await cg.get_variable(config[f"{svc}_key"])))
    for key, (setter, _) in OUTPUTS.items():
        if key in config:
            cg.add(getattr(var, setter)(await sensor.new_sensor(config[key])))
    for key, setter in TEXT_OUTPUTS.items():
        if key in config:
            cg.add(getattr(var, setter)(await text_sensor.new_text_sensor(config[key])))
