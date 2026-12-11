import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.const import CONF_ID, CONF_KEY

DEPENDENCIES = ["network"]
AUTO_LOAD = ["json", "sensor", "text_sensor"]

CONF_WX_FEED_ID = "wx_feed_id"

wx_feed_ns = cg.esphome_ns.namespace("wx_feed")
WxFeed = wx_feed_ns.class_("WxFeed", cg.Component)

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(): cv.declare_id(WxFeed),
        cv.Optional("port", default=45120): cv.port,
        # MET Norway forecast; their terms require the app's name and a
        # contact (website or e-mail) here
        cv.Optional("forecast_user_agent"): cv.string_strict,
    }
).extend(cv.COMPONENT_SCHEMA)

# Field names in the receiver's broadcast, plus the ones worked out here
KEY = cv.All(cv.string_strict, cv.Length(min=1, max=24))


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    cg.add(var.set_port(config["port"]))
    if "forecast_user_agent" in config:
        cg.add(var.set_forecast_user_agent(config["forecast_user_agent"]))
