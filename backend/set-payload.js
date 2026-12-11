// Replacement code for the existing "Set Payload" function node (GET /dashboard).
// Adds the "sleep" field and an empty forecast fallback; everything else is unchanged.

// Seconds the dashboard should sleep: every 10 min during the day,
// at night (23:00-06:00) until 06:00. Same helper in "Set Payload" and "Build Energy Payload".
function dashboardSleepSecs(timeZone) {
    const DAY_SECS = 600, NIGHT_START = 23, NIGHT_END = 6;
    const p = Object.fromEntries(new Intl.DateTimeFormat("en-GB", {
        timeZone, hour: "2-digit", minute: "2-digit", second: "2-digit", hourCycle: "h23"
    }).formatToParts(new Date()).map(x => [x.type, x.value]));
    const h = Number(p.hour);
    if (h >= NIGHT_START || h < NIGHT_END) {
        const nowSecs = h * 3600 + Number(p.minute) * 60 + Number(p.second);
        return (NIGHT_END * 3600 - nowSecs + 86400) % 86400;
    }
    return DAY_SECS;
}

const date = new Date()
const dateString = date.toLocaleDateString('de-DE', {
    weekday: 'narrow',
    year: 'numeric',
    month: '2-digit',
    day: '2-digit',
});

// Lookup: entity_id -> state
const states = Object.fromEntries(
    (Array.isArray(msg.payload) ? msg.payload : []).map(e => [e.entity_id, e.state])
);

// Returns the numeric state, or -1 if missing / unknown / unavailable
const val = (id) => {
    const s = states[id];
    return (s === undefined || s === "unknown" || s === "unavailable") ? -1 : s;
};

msg.payload = {
    updated: dateString.slice(3) + ' ' + date.toLocaleTimeString('de-DE'),
    sleep: dashboardSleepSecs("Europe/Berlin"),
    // Empty until the hourly weather fetch has run once after a Node-RED restart.
    weather: global.get("weatherForecast") || { hourly: [] },
    "outdoor-temp-sensor": {
        temperature: val("sensor.bathroom_temperature"),
        humidity: val("sensor.bathroom_humidity")
    },
    "living-temp-sensor": {
        temperature: val("sensor.living_temperature"),
        humidity: val("sensor.living_humidity")
    },
    "sleep-temp-sensor": {
        temperature: val("sensor.sleep_temperature"),
        humidity: val("sensor.sleep_humidity")
    }
};

return msg
