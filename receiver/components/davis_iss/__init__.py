import esphome.codegen as cg
import esphome.config_validation as cv
from esphome import pins
from esphome.components import spi
from esphome.const import CONF_ID

CODEOWNERS = []
DEPENDENCIES = ["spi"]
MULTI_CONF = False

CONF_DAVIS_ISS_ID = "davis_iss_id"
CONF_RESET_PIN = "reset_pin"
CONF_DIO0_PIN = "dio0_pin"
CONF_ISS_ID = "iss_id"
CONF_WIND_ID = "wind_id"
CONF_RAIN_TIP = "rain_per_tip"
CONF_FREQ_OFFSET = "frequency_offset"
CONF_BOARD_MHZ = "board_mhz"
CONF_REGION = "region"

REGIONS = {"auto": -1, "US": 0, "EU": 1, "AU": 2, "NZ": 3, "JP": 4, "IN": 5, "RU": 6, "RU2": 7, "TW": 8}

davis_iss_ns = cg.esphome_ns.namespace("davis_iss")
DavisISSComponent = davis_iss_ns.class_("DavisISSComponent", cg.Component, spi.SPIDevice)

CONFIG_SCHEMA = (
    cv.Schema(
        {
            cv.GenerateID(): cv.declare_id(DavisISSComponent),
            cv.Required(CONF_RESET_PIN): pins.internal_gpio_output_pin_schema,
            cv.Required(CONF_DIO0_PIN): pins.internal_gpio_input_pin_schema,
            cv.Optional(CONF_ISS_ID, default=0): cv.int_range(min=0, max=8),
            cv.Optional(CONF_WIND_ID, default=0): cv.int_range(min=0, max=8),
            cv.Optional(CONF_RAIN_TIP, default=0.2): cv.positive_float,
            cv.Optional(CONF_FREQ_OFFSET, default=0): cv.int_range(min=-50000, max=50000),
            cv.Optional(CONF_BOARD_MHZ, default=868): cv.one_of(868, 915, int=True),
            cv.Optional(CONF_REGION, default="auto"): cv.one_of(*REGIONS, upper=False),
        }
    )
    .extend(cv.COMPONENT_SCHEMA)
    .extend(spi.spi_device_schema(cs_pin_required=True))
)


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    await spi.register_spi_device(var, config)
    cg.add(var.set_reset_pin(await cg.gpio_pin_expression(config[CONF_RESET_PIN])))
    cg.add(var.set_dio0_pin(await cg.gpio_pin_expression(config[CONF_DIO0_PIN])))
    cg.add(var.set_iss_id(config[CONF_ISS_ID]))
    cg.add(var.set_wind_id(config[CONF_WIND_ID]))
    cg.add(var.set_rain_tip_mm(config[CONF_RAIN_TIP]))
    cg.add(var.set_freq_offset(config[CONF_FREQ_OFFSET]))
    cg.add(var.set_high_band_board(config[CONF_BOARD_MHZ] == 915))
    cg.add(var.set_region(REGIONS[config[CONF_REGION]]))
