import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.components import sensor
from esphome.const import (
    CONF_HUMIDITY,
    CONF_TEMPERATURE,
    CONF_WIND_DIRECTION_DEGREES,
    CONF_WIND_SPEED,
    DEVICE_CLASS_HUMIDITY,
    DEVICE_CLASS_IRRADIANCE,
    DEVICE_CLASS_PRECIPITATION,
    DEVICE_CLASS_PRECIPITATION_INTENSITY,
    DEVICE_CLASS_SIGNAL_STRENGTH,
    DEVICE_CLASS_TEMPERATURE,
    DEVICE_CLASS_WIND_SPEED,
    ENTITY_CATEGORY_DIAGNOSTIC,
    STATE_CLASS_MEASUREMENT,
    STATE_CLASS_TOTAL_INCREASING,
    UNIT_CELSIUS,
    UNIT_DECIBEL_MILLIWATT,
    UNIT_DEGREES,
    UNIT_PERCENT,
)
from . import CONF_DAVIS_ISS_ID, DavisISSComponent

CONF_WIND_GUST = "wind_gust"
CONF_RAIN_TOTAL = "rain_total"
CONF_RAIN_RATE = "rain_rate"
CONF_SOLAR = "solar_radiation"
CONF_UV = "uv_index"
CONF_RSSI = "signal_strength"
CONF_RECEPTION_ISS = "reception_iss"
CONF_RECEPTION_WIND = "reception_wind"

UNIT_MPH = "mph"

SENSORS = {
    CONF_WIND_SPEED: sensor.sensor_schema(
        unit_of_measurement=UNIT_MPH, accuracy_decimals=0,
        device_class=DEVICE_CLASS_WIND_SPEED, state_class=STATE_CLASS_MEASUREMENT),
    CONF_WIND_DIRECTION_DEGREES: sensor.sensor_schema(
        unit_of_measurement=UNIT_DEGREES, accuracy_decimals=0, icon="mdi:compass-outline",
        state_class=STATE_CLASS_MEASUREMENT),
    CONF_WIND_GUST: sensor.sensor_schema(
        unit_of_measurement=UNIT_MPH, accuracy_decimals=0,
        device_class=DEVICE_CLASS_WIND_SPEED, state_class=STATE_CLASS_MEASUREMENT),
    CONF_TEMPERATURE: sensor.sensor_schema(
        unit_of_measurement=UNIT_CELSIUS, accuracy_decimals=1,
        device_class=DEVICE_CLASS_TEMPERATURE, state_class=STATE_CLASS_MEASUREMENT),
    CONF_HUMIDITY: sensor.sensor_schema(
        unit_of_measurement=UNIT_PERCENT, accuracy_decimals=0,
        device_class=DEVICE_CLASS_HUMIDITY, state_class=STATE_CLASS_MEASUREMENT),
    CONF_RAIN_TOTAL: sensor.sensor_schema(
        unit_of_measurement="mm", accuracy_decimals=1,
        device_class=DEVICE_CLASS_PRECIPITATION, state_class=STATE_CLASS_TOTAL_INCREASING),
    CONF_RAIN_RATE: sensor.sensor_schema(
        unit_of_measurement="mm/h", accuracy_decimals=1,
        device_class=DEVICE_CLASS_PRECIPITATION_INTENSITY, state_class=STATE_CLASS_MEASUREMENT),
    CONF_SOLAR: sensor.sensor_schema(
        unit_of_measurement="W/m²", accuracy_decimals=0,
        device_class=DEVICE_CLASS_IRRADIANCE, state_class=STATE_CLASS_MEASUREMENT),
    CONF_UV: sensor.sensor_schema(
        accuracy_decimals=1, icon="mdi:sun-wireless", state_class=STATE_CLASS_MEASUREMENT),
    CONF_RSSI: sensor.sensor_schema(
        unit_of_measurement=UNIT_DECIBEL_MILLIWATT, accuracy_decimals=0,
        device_class=DEVICE_CLASS_SIGNAL_STRENGTH, state_class=STATE_CLASS_MEASUREMENT,
        entity_category=ENTITY_CATEGORY_DIAGNOSTIC),
    CONF_RECEPTION_ISS: sensor.sensor_schema(
        unit_of_measurement=UNIT_PERCENT, accuracy_decimals=0, icon="mdi:access-point",
        state_class=STATE_CLASS_MEASUREMENT, entity_category=ENTITY_CATEGORY_DIAGNOSTIC),
    CONF_RECEPTION_WIND: sensor.sensor_schema(
        unit_of_measurement=UNIT_PERCENT, accuracy_decimals=0, icon="mdi:access-point",
        state_class=STATE_CLASS_MEASUREMENT, entity_category=ENTITY_CATEGORY_DIAGNOSTIC),
}

SETTERS = {
    CONF_WIND_SPEED: "set_wind_speed_sensor",
    CONF_WIND_DIRECTION_DEGREES: "set_wind_direction_sensor",
    CONF_WIND_GUST: "set_wind_gust_sensor",
    CONF_TEMPERATURE: "set_temperature_sensor",
    CONF_HUMIDITY: "set_humidity_sensor",
    CONF_RAIN_TOTAL: "set_rain_total_sensor",
    CONF_RAIN_RATE: "set_rain_rate_sensor",
    CONF_SOLAR: "set_solar_sensor",
    CONF_UV: "set_uv_sensor",
    CONF_RSSI: "set_rssi_sensor",
    CONF_RECEPTION_ISS: "set_reception_iss_sensor",
    CONF_RECEPTION_WIND: "set_reception_wind_sensor",
}

CONFIG_SCHEMA = cv.Schema(
    {cv.GenerateID(CONF_DAVIS_ISS_ID): cv.use_id(DavisISSComponent)}
).extend({cv.Optional(k): v for k, v in SENSORS.items()})


async def to_code(config):
    hub = await cg.get_variable(config[CONF_DAVIS_ISS_ID])
    for key, setter in SETTERS.items():
        if key in config:
            sens = await sensor.new_sensor(config[key])
            cg.add(getattr(hub, setter)(sens))
