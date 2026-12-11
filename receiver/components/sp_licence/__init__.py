import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.components import text, text_sensor
from esphome.const import CONF_ID

DEPENDENCIES = ["network"]
AUTO_LOAD = ["json", "text_sensor"]

sp_licence_ns = cg.esphome_ns.namespace("sp_licence")
Licence = sp_licence_ns.class_("Licence", cg.Component)

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(): cv.declare_id(Licence),
        cv.Required("key"): cv.use_id(text.Text),
        # Polar: Settings > Identifiers > Organization ID
        cv.Required("organization_id"): cv.string_strict,
        cv.Optional("api", default="https://api.polar.sh"): cv.url,
        # Website switch: {"enforce": true} turns the subscription on
        cv.Required("config_url"): cv.url,
        cv.Optional("enforce_default", default=False): cv.boolean,
        cv.Required("renew_url"): cv.string_strict,
        cv.Optional("status"): text_sensor.text_sensor_schema(),
    }
).extend(cv.COMPONENT_SCHEMA)


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    cg.add(var.set_key_text(await cg.get_variable(config["key"])))
    cg.add(var.set_organization_id(config["organization_id"]))
    cg.add(var.set_api_base(config["api"].rstrip("/")))
    cg.add(var.set_config_url(config["config_url"]))
    cg.add(var.set_enforce_default(config["enforce_default"]))
    cg.add(var.set_renew_url(config["renew_url"]))
    if "status" in config:
        cg.add(var.set_status_sensor(await text_sensor.new_text_sensor(config["status"])))
