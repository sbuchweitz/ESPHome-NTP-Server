from esphome import pins
import esphome.codegen as cg
from esphome.components import gps, socket, time
import esphome.config_validation as cv
from esphome.const import CONF_ID, CONF_PORT, CONF_TIME_ID

CODEOWNERS = ["@sbuchweitz"]
DEPENDENCIES = ["network"]
AUTO_LOAD = ["socket"]

CONF_GPS_ID = "gps_id"
CONF_PPS_PIN = "pps_pin"
CONF_STRATUM = "stratum"
CONF_REFERENCE_ID = "reference_id"
CONF_MAX_SYNC_AGE = "max_sync_age"
CONF_OFFSET = "offset"
CONF_ACCURACY = "accuracy"

ntp_server_ns = cg.esphome_ns.namespace("ntp_server")
NTPServer = ntp_server_ns.class_("NTPServer", cg.Component)


def _reference_id(value):
    value = cv.string_strict(value)
    if not 1 <= len(value) <= 4 or not value.isascii():
        raise cv.Invalid("reference_id must be 1 to 4 ASCII characters, like GPS or PPS")
    return value


def _one_source(config):
    if (CONF_GPS_ID in config) == (CONF_TIME_ID in config):
        raise cv.Invalid(
            "Set either gps_id (a GPS module: best) or time_id (any other time source)"
        )
    if CONF_PPS_PIN in config and CONF_GPS_ID not in config:
        raise cv.Invalid("pps_pin needs gps_id")
    return config


CONFIG_SCHEMA = cv.All(
    cv.Schema(
        {
            cv.GenerateID(): cv.declare_id(NTPServer),
            # Follow a GPS module's sentences directly, and its pulse if pps_pin is set.
            cv.Optional(CONF_GPS_ID): cv.use_id(gps.GPS),
            cv.Optional(CONF_PPS_PIN): pins.internal_gpio_input_pin_schema,
            # Or serve the device clock, kept by any time component.
            cv.Optional(CONF_TIME_ID): cv.use_id(time.RealTimeClock),
            cv.Optional(CONF_PORT, default=123): cv.int_range(min=1, max=65535),
            # 1 for a reference clock such as GPS; upstream stratum + 1 for anything else.
            cv.Optional(CONF_STRATUM, default=1): cv.int_range(min=1, max=15),
            # Sent at stratum 1 only: above it the field would have to be the upstream's address.
            cv.Optional(CONF_REFERENCE_ID, default="GPS"): _reference_id,
            # Without a sync for this long the server stops answering.
            cv.Optional(CONF_MAX_SYNC_AGE, default="1h"): cv.All(
                cv.positive_time_period_milliseconds,
                cv.Range(min=cv.TimePeriod(seconds=1), max=cv.TimePeriod(days=30)),
            ),
            # With gps_id: how long after its second a time sentence arrives, used until the
            # pulse has measured it. With time_id: added to every timestamp served.
            cv.Optional(CONF_OFFSET, default="0ms"): cv.All(
                cv.time_period, cv.Range(min=cv.TimePeriod(), max=cv.TimePeriod(seconds=2))
            ),
            # How far the served time may be off right after a sync, sent as root dispersion,
            # when there is no pulse. Default: 100 ms with gps_id, 1 s with time_id.
            cv.Optional(CONF_ACCURACY): cv.All(
                cv.positive_time_period_milliseconds,
                cv.Range(min=cv.TimePeriod(milliseconds=1), max=cv.TimePeriod(seconds=16)),
            ),
        }
    ).extend(cv.COMPONENT_SCHEMA),
    _one_source,
    socket.consume_sockets(1, "ntp_server", socket.SocketType.UDP),
)


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    if CONF_GPS_ID in config:
        cg.add_define("USE_NTP_SERVER_GPS")
        parent = await cg.get_variable(config[CONF_GPS_ID])
        await gps.register_listener(parent, var)
        if CONF_PPS_PIN in config:
            cg.add_define("USE_NTP_SERVER_PPS")
            pin = await cg.gpio_pin_expression(config[CONF_PPS_PIN])
            cg.add(var.set_pps_pin(pin))
        default_accuracy_ms = 100
    else:
        cg.add_define("USE_NTP_SERVER_TIME")
        clock = await cg.get_variable(config[CONF_TIME_ID])
        cg.add(var.set_time(clock))
        default_accuracy_ms = 1000
    cg.add(var.set_port(config[CONF_PORT]))
    cg.add(var.set_stratum(config[CONF_STRATUM]))
    cg.add(var.set_reference_id(config[CONF_REFERENCE_ID]))
    cg.add(var.set_max_sync_age(config[CONF_MAX_SYNC_AGE].total_milliseconds))
    cg.add(var.set_offset_us(int(config[CONF_OFFSET].total_microseconds)))
    accuracy = config.get(CONF_ACCURACY)
    cg.add(
        var.set_accuracy_ms(
            accuracy.total_milliseconds if accuracy is not None else default_accuracy_ms
        )
    )
