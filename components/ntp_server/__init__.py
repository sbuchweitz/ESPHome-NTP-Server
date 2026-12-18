import esphome.codegen as cg
from esphome.components import socket, time
import esphome.config_validation as cv
from esphome.const import CONF_ID, CONF_PORT, CONF_TIME_ID

CODEOWNERS = ["@sbuchweitz"]
DEPENDENCIES = ["network", "time"]
AUTO_LOAD = ["socket"]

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


CONFIG_SCHEMA = cv.All(
    cv.Schema(
        {
            cv.GenerateID(): cv.declare_id(NTPServer),
            cv.GenerateID(CONF_TIME_ID): cv.use_id(time.RealTimeClock),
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
            # Added to every timestamp served, to make up for a time source that sets the
            # clock late (NMEA time arrives some hundred milliseconds after its second).
            cv.Optional(CONF_OFFSET, default="0ms"): cv.All(
                cv.time_period, cv.Range(min=cv.TimePeriod(), max=cv.TimePeriod(seconds=2))
            ),
            # How far the served time may be off right after a sync, sent as root dispersion.
            # ESPHome steps the clock only when it is more than a second off, so 1 s is honest
            # for GPS NMEA time. Clients weigh the server by it: too small a value makes them
            # prefer this server over better ones.
            cv.Optional(CONF_ACCURACY, default="1s"): cv.All(
                cv.positive_time_period_milliseconds,
                cv.Range(min=cv.TimePeriod(milliseconds=1), max=cv.TimePeriod(seconds=16)),
            ),
        }
    ).extend(cv.COMPONENT_SCHEMA),
    socket.consume_sockets(1, "ntp_server", socket.SocketType.UDP),
)


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    clock = await cg.get_variable(config[CONF_TIME_ID])
    cg.add(var.set_time(clock))
    cg.add(var.set_port(config[CONF_PORT]))
    cg.add(var.set_stratum(config[CONF_STRATUM]))
    cg.add(var.set_reference_id(config[CONF_REFERENCE_ID]))
    cg.add(var.set_max_sync_age(config[CONF_MAX_SYNC_AGE].total_milliseconds))
    cg.add(var.set_offset_us(int(config[CONF_OFFSET].total_microseconds)))
    cg.add(var.set_accuracy_ms(config[CONF_ACCURACY].total_milliseconds))
